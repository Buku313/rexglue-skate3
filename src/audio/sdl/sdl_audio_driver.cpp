/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

#include <rex/assert.h>
#include <rex/audio/conversion.h>
#include <rex/audio/flags.h>
#include <rex/audio/sdl/sdl_audio_driver.h>
#include <rex/cvar.h>
#include <rex/dbg.h>
#include <rex/logging.h>
#include <rex/perf/counter.h>
#include <SDL3/SDL.h>

REXCVAR_DEFINE_BOOL(audio_mute, false, "Audio", "Mute audio output");

REXCVAR_DEFINE_BOOL(audio_realtime_credit_pacing, true, "Audio",
                    "Limit the rate at which consumed audio frames release guest submission "
                    "credits to slightly above real time. Prevents a misbehaving audio device "
                    "(e.g. a Bluetooth headset in a broken state) from running the guest audio "
                    "clock - and anything synchronized to it, like video playback - several "
                    "times too fast.")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

#if defined(__ANDROID__)
constexpr bool kDefaultAudioStats = true;
constexpr int32_t kDefaultAudioChannels = 2;
#else
constexpr bool kDefaultAudioStats = false;
constexpr int32_t kDefaultAudioChannels = 0;
#endif

REXCVAR_DEFINE_BOOL(audio_stats, kDefaultAudioStats, "Audio",
                    "Log a 5-second audio pipeline stats line: device callback rate/gaps, "
                    "frames consumed vs real time, silence insertions (underruns), queue "
                    "depth and pacing state. Turn on when diagnosing robotic/slowed/"
                    "crackling audio reports.")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_INT32(audio_device_channels, kDefaultAudioChannels, "Audio",
                     "Channel count to open the audio device with (0 = ask the device, "
                     "2 = force stereo and do the 5.1 fold ourselves, 6 = force 5.1). "
                     "SDL clamps the device to at least the requested channel count, and "
                     "the iOS backend deliberately never adjusts it, so 'ask the device' "
                     "always answers 6 there - the built-in stereo fold is then left to "
                     "CoreAudio on an untested route. Force 2 to take our own downmix.")
    .range(0, 6);

REXCVAR_DEFINE_INT32(audio_device_sample_frames, 0, "Audio",
                     "Requested audio device buffer size in sample frames (0 = backend default). "
                     "Larger values (e.g. 1024 or 2048) add latency but tolerate scheduling "
                     "hiccups better - try this against crackling, especially on Linux.")
    .range(0, 8192);

// Defined in src/core/logging.cpp; used to place a relative dump next to the
// log, which is the one directory known to be writable on every platform.
REXCVAR_DECLARE(std::string, log_file);

REXCVAR_DEFINE_STRING(
    audio_dump_path, "", "Audio",
    "Diagnostic tap. When set to a file path, every frame the guest mixer "
    "submits is appended there as raw bytes: 256 frames of 6 channels of "
    "BIG-ENDIAN float32, stored per-channel (planar/sequential), 6144 bytes "
    "per submit. This is the guest's own mix output, captured before our "
    "5.1->stereo fold, so it distinguishes 'the game handed us bad audio' from "
    "'we mangled good audio'. A RELATIVE path is placed next to log_file, which "
    "avoids having to know the sandbox container path on iOS - it moves on "
    "every reinstall. Empty disables the tap.");

REXCVAR_DEFINE_INT32(
    audio_dump_max_frames, 4000, "Audio",
    "Frames to capture before audio_dump_path stops writing. 4000 frames is "
    "about 21 seconds and 24 MB.")
    .range(1, 200000);

namespace {

uint64_t AudioNowNs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

}  // namespace

namespace rex::audio::sdl {

SDLAudioDriver::SDLAudioDriver(memory::Memory* memory, rex::thread::Semaphore* semaphore)
    : AudioDriver(memory), semaphore_(semaphore) {}

SDLAudioDriver::~SDLAudioDriver() {
  assert_true(frames_queued_.empty());
  assert_true(frames_unused_.empty());
}

bool SDLAudioDriver::Initialize() {
  // Prevent SDL from interfering with timer resolution (causes FPS drops)
  SDL_SetHintWithPriority(SDL_HINT_TIMER_RESOLUTION, "0", SDL_HINT_OVERRIDE);

  // Set audio category for proper OS audio handling
  SDL_SetHint(SDL_HINT_AUDIO_CATEGORY, "playback");

  // Set app name for audio device identification
  SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING, "rexglue");

  int32_t requested_sample_frames = REXCVAR_GET(audio_device_sample_frames);
  if (requested_sample_frames > 0) {
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES,
                std::to_string(requested_sample_frames).c_str());
  }

  if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    REXAPU_ERROR("SDL_InitSubSystem(SDL_INIT_AUDIO) failed: {}", SDL_GetError());
    return false;
  }
  sdl_initialized_ = true;

  // 0 asks the device; 2 or 6 pins it. Anything else is treated as "ask".
  const int32_t forced_channels = REXCVAR_GET(audio_device_channels);
  const uint8_t initial_channels =
      (forced_channels == 2 || forced_channels == 6)
          ? static_cast<uint8_t>(forced_channels)
          : static_cast<uint8_t>(frame_channels_);

  SDL_AudioSpec desired_spec = {};
  SDL_AudioSpec obtained_spec = {};
  desired_spec.freq = frame_frequency_;
  desired_spec.format = SDL_AUDIO_F32LE;
  desired_spec.channels = initial_channels;
  sdl_device_channels_ = initial_channels;
  sdl_stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &desired_spec,
                                          SDLCallback, this);
  if (!sdl_stream_) {
    REXAPU_ERROR("SDL_OpenAudioDeviceStream() failed: {}", SDL_GetError());
    return false;
  }

  SDL_AudioDeviceID sdl_device = SDL_GetAudioStreamDevice(sdl_stream_);
  if (!sdl_device) {
    REXAPU_ERROR("SDL_GetAudioStreamDevice() failed: {}", SDL_GetError());
    return false;
  }

  if (!SDL_GetAudioDeviceFormat(sdl_device, &obtained_spec, NULL)) {
    REXAPU_WARN("SDL_GetAudioDeviceFormat() failed: {}", SDL_GetError());
    obtained_spec = desired_spec;
  }

  if (forced_channels == 0 && obtained_spec.channels == 2) {
    SDL_DestroyAudioStream(sdl_stream_);
    sdl_stream_ = nullptr;
    desired_spec.channels = 2;
    sdl_device_channels_ = 2;
    sdl_stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &desired_spec,
                                            SDLCallback, this);
    if (!sdl_stream_) {
      REXAPU_ERROR("SDL_OpenAudioDeviceStream() stereo fallback failed: {}", SDL_GetError());
      return false;
    }
    sdl_device = SDL_GetAudioStreamDevice(sdl_stream_);
    if (!sdl_device) {
      REXAPU_ERROR("SDL_GetAudioStreamDevice() failed after stereo fallback: {}", SDL_GetError());
      return false;
    }
  }

  if (!SDL_ResumeAudioDevice(sdl_device)) {
    REXAPU_ERROR("SDL_ResumeAudioDevice() failed: {}", SDL_GetError());
    return false;
  }

  // Publish the buffer length the backend chose so the settings UI can show
  // what "auto" resolves to, only meaningful when no explicit size was
  // requested (the device otherwise just reflects the request). Queried
  // after the stereo fallback so it reflects the device actually in use.
  if (requested_sample_frames <= 0) {
    SDL_AudioSpec active_spec = {};
    int device_sample_frames = 0;
    if (SDL_GetAudioDeviceFormat(sdl_device, &active_spec, &device_sample_frames) &&
        device_sample_frames > 0) {
      SetAutoDeviceSampleFrames(device_sample_frames);
    }
  }

  // What the device actually settled on was never recorded anywhere, which
  // made every audio report on this port guesswork. The guest side is fixed at
  // 48000Hz / 6ch / 256 samples per frame (187.5 frames a second); a device
  // that disagrees on rate is resampled by SDL, and one that disagrees on
  // channels decides whether our own 5.1 fold runs at all.
  {
    SDL_AudioSpec active_spec = {};
    int device_sample_frames = 0;
    if (SDL_GetAudioDeviceFormat(sdl_device, &active_spec, &device_sample_frames)) {
      REXAPU_INFO(
          "SDLAudioDriver: device freq={}Hz channels={} sample_frames={} ({:.1f}ms); "
          "guest 48000Hz/6ch/256 -> pushing {}ch, fold={}",
          active_spec.freq, active_spec.channels, device_sample_frames,
          active_spec.freq > 0 ? (double(device_sample_frames) * 1000.0 / active_spec.freq) : 0.0,
          uint32_t(sdl_device_channels_),
          sdl_device_channels_ == 2 ? "ours (5.1->stereo)" : "device");
    }
  }

  return true;
}

void SDLAudioDriver::SubmitFrame(uint32_t frame_ptr) {
  const auto input_frame = memory_->TranslateVirtual<float*>(frame_ptr);
  float* output_frame;
  {
    std::unique_lock<std::mutex> guard(frames_mutex_);
    if (frames_unused_.empty()) {
      output_frame = new float[frame_samples_];
    } else {
      output_frame = frames_unused_.top();
      frames_unused_.pop();
    }
  }

  std::memcpy(output_frame, input_frame, frame_samples_ * sizeof(float));

  if (REXCVAR_GET(audio_stats)) {
    // An all-zero frame is the dropout: the mixer met its deadline and handed
    // us nothing to play. Endian-safe - a big-endian float is zero only when
    // all four of its bytes are, and any other bit pattern (denormal, NaN)
    // compares unequal to 0.0f whichever way it is read.
    bool silent = true;
    for (uint32_t i = 0; i < frame_samples_; i++) {
      if (output_frame[i] != 0.0f) {
        silent = false;
        break;
      }
    }
    stats_mix_submits_.fetch_add(1, std::memory_order_relaxed);
    if (silent) {
      stats_mix_silent_.fetch_add(1, std::memory_order_relaxed);
      mix_silence_run_++;
    } else if (mix_silence_run_) {
      // Runs are what the ear hears. A long run is the game being quiet; a
      // 1-3 frame run (5-16ms) is a hole punched in music that is still
      // playing, and on iOS those came one per 16.7ms guest frame.
      stats_mix_gaps_.fetch_add(1, std::memory_order_relaxed);
      if (mix_silence_run_ <= 3) {
        stats_mix_gaps_short_.fetch_add(1, std::memory_order_relaxed);
      }
      mix_silence_run_ = 0;
    }
  }

  if (!REXCVAR_GET(audio_dump_path).empty()) {
    // Only the guest audio worker reaches SubmitFrame, but guard anyway: the
    // cost is uncontended and this runs under the global critical region.
    static std::mutex dump_mutex;
    static std::ofstream dump_file;
    static int32_t dump_frames = 0;
    std::lock_guard<std::mutex> dump_guard(dump_mutex);
    if (!dump_file.is_open() && dump_frames == 0) {
      std::filesystem::path dump_path(REXCVAR_GET(audio_dump_path));
      if (dump_path.is_relative()) {
        const std::filesystem::path log_path(REXCVAR_GET(log_file));
        if (!log_path.empty()) {
          dump_path = log_path.parent_path() / dump_path;
        }
      }
      dump_file.open(dump_path, std::ios::binary | std::ios::trunc);
      if (dump_file.is_open()) {
        REXAPU_INFO("SDLAudioDriver: dumping guest mix to '{}' ({} frames max)",
                    dump_path.string(), REXCVAR_GET(audio_dump_max_frames));
      } else {
        REXAPU_ERROR("SDLAudioDriver: could not open audio_dump_path '{}'",
                     dump_path.string());
      }
    }
    // Skip the run-up: the guest mixer submits silence from the moment the
    // audio system starts, which is long before the game plays anything, so a
    // capture that began at the first submit was 100% zeros. Start at the
    // first frame carrying signal, then keep everything after it - including
    // silence, because the gaps are the thing being diagnosed.
    static bool dump_started = false;
    if (!dump_started) {
      for (uint32_t i = 0; i < frame_samples_; i++) {
        if (output_frame[i] != 0.0f) {
          dump_started = true;
          break;
        }
      }
      if (dump_started) {
        REXAPU_INFO("SDLAudioDriver: guest mix dump armed (first frame with signal)");
      }
    }
    if (dump_file.is_open() && dump_started) {
      if (dump_frames < REXCVAR_GET(audio_dump_max_frames)) {
        dump_file.write(reinterpret_cast<const char*>(output_frame),
                        std::streamsize(frame_samples_ * sizeof(float)));
        dump_frames++;
      } else {
        dump_file.flush();
        dump_file.close();
        REXAPU_INFO("SDLAudioDriver: guest mix dump complete ({} frames)", dump_frames);
      }
    }
  }

  static uint32_t sdl_submit_count = 0;
  if (sdl_submit_count < 10) {
    std::unique_lock<std::mutex> guard(frames_mutex_);
    REXAPU_DEBUG("SDLAudioDriver::SubmitFrame: frame_ptr={:08X} queued_count={}", frame_ptr,
                 frames_queued_.size() + 1);
    sdl_submit_count++;
  }

  {
    std::unique_lock<std::mutex> guard(frames_mutex_);
    frames_queued_.push(output_frame);
    PROFILE_BUFFER_QUEUE_DEPTH(static_cast<int64_t>(frames_queued_.size()));
  }
  frames_available_cv_.notify_one();
}

size_t SDLAudioDriver::QueuedFrameCount() const {
  std::unique_lock<std::mutex> guard(frames_mutex_);
  return frames_queued_.size();
}

void SDLAudioDriver::Shutdown() {
  if (sdl_stream_) {
    SDL_DestroyAudioStream(sdl_stream_);
    sdl_stream_ = nullptr;
  }
  if (sdl_initialized_) {
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    sdl_initialized_ = false;
  }
  std::unique_lock<std::mutex> guard(frames_mutex_);
  while (!frames_unused_.empty()) {
    delete[] frames_unused_.top();
    frames_unused_.pop();
  }
  while (!frames_queued_.empty()) {
    delete[] frames_queued_.front();
    frames_queued_.pop();
  }
}

void SDLAudioDriver::SDLCallback(void* userdata, SDL_AudioStream* stream, int additional_amount,
                                 [[maybe_unused]] int total_amount) {
  SCOPE_profile_cpu_f("apu");
  if (!userdata || !stream) {
    REXAPU_ERROR("SDLAudioDriver::SDLCallback called with nullptr.");
    return;
  }
  const auto driver = static_cast<SDLAudioDriver*>(userdata);
  const int sample_count =
      static_cast<int>(channel_samples_ * std::max<uint8_t>(driver->sdl_device_channels_, 1));
  const int len = static_cast<int>(sizeof(float) * sample_count);
  float* data = SDL_stack_alloc(float, sample_count);
  if (!data) {
    REXAPU_ERROR("SDLAudioDriver::SDLCallback failed to allocate {} samples", sample_count);
    return;
  }
  const bool stats_enabled = REXCVAR_GET(audio_stats);
  if (stats_enabled) {
    const uint64_t now_ns = AudioNowNs();
    if (!driver->stats_window_start_ns_) {
      driver->stats_window_start_ns_ = now_ns;
    }
    if (driver->stats_last_callback_ns_) {
      driver->stats_max_callback_gap_ns_ =
          std::max(driver->stats_max_callback_gap_ns_, now_ns - driver->stats_last_callback_ns_);
    }
    driver->stats_last_callback_ns_ = now_ns;
    driver->stats_callbacks_++;
    {
      std::unique_lock<std::mutex> guard(driver->frames_mutex_);
      const size_t depth = driver->frames_queued_.size();
      driver->stats_queue_min_ = std::min(driver->stats_queue_min_, depth);
      driver->stats_queue_max_ = std::max(driver->stats_queue_max_, depth);
    }
  }
  // Bounded budget for waiting on frames the guest owes us: a large device
  // quantum (PipeWire force-quantum / Bluetooth / HDMI sinks) can request more
  // audio per callback than the credit pool depth, so the queue legitimately
  // runs dry mid-request while the guest is mixing the frames we just
  // credited. Waiting a few ms for those beats splicing silence. Scaled to
  // half the request duration so small-buffer backends never risk their own
  // deadline; only spent when credits were released this callback (an idle
  // guest - loading screens, shutdown - never engages it).
  const int64_t request_chunks = (int64_t(additional_amount) + len - 1) / len;
  int64_t wait_budget_ns =
      std::min<int64_t>(15000000, request_chunks * int64_t(channel_samples_) * 1000000000ll /
                                      int64_t(frame_frequency_) / 2);
  // Grant credits deferred by the real-time pacer once enough time has passed.
  uint64_t credits_released = driver->ReleasePacedCredits(0);
  while (additional_amount > 0) {
    static uint32_t sdl_callback_count = 0;
    float* buffer = nullptr;
    {
      std::unique_lock<std::mutex> guard(driver->frames_mutex_);
      if (driver->frames_queued_.empty() && credits_released && wait_budget_ns > 0) {
        const auto wait_start = std::chrono::steady_clock::now();
        driver->frames_available_cv_.wait_for(guard, std::chrono::nanoseconds(wait_budget_ns),
                                              [&] { return !driver->frames_queued_.empty(); });
        wait_budget_ns -= std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now() - wait_start)
                              .count();
      }
      if (!driver->frames_queued_.empty()) {
        buffer = driver->frames_queued_.front();
        driver->frames_queued_.pop();
        PROFILE_BUFFER_QUEUE_DEPTH(static_cast<int64_t>(driver->frames_queued_.size()));
      }
    }

    if (!buffer) {
      if (sdl_callback_count < 10) {
        REXAPU_DEBUG("SDLCallback: no frames queued (silence)");
        sdl_callback_count++;
      }
      if (stats_enabled) {
        driver->stats_silence_chunks_++;
      }
      std::memset(data, 0, len);
      if (!SDL_PutAudioStreamData(stream, data, len)) {
        REXAPU_ERROR("SDL_PutAudioStreamData() failed while filling silence: {}", SDL_GetError());
        break;
      }
      additional_amount -= len;
    } else {
      if (REXCVAR_GET(audio_mute)) {
        std::memset(data, 0, len);
      } else {
        switch (driver->sdl_device_channels_) {
          case 2:
            conversion::sequential_6_BE_to_interleaved_2_LE(data, buffer, channel_samples_);
            break;
          case 6:
            conversion::sequential_6_BE_to_interleaved_6_LE(data, buffer, channel_samples_);
            break;
          default:
            // `data` is SDL_stack_alloc (alloca) and therefore uninitialized,
            // and assert_unhandled_case compiles to nothing under NDEBUG - so
            // in a release build an unexpected channel count pushed raw stack
            // contents to the speaker. Emit silence instead.
            std::memset(data, 0, len);
            assert_unhandled_case(driver->sdl_device_channels_);
            break;
        }
      }
      bool submitted = SDL_PutAudioStreamData(stream, data, len);
      {
        std::unique_lock<std::mutex> guard(driver->frames_mutex_);
        driver->frames_unused_.push(buffer);
      }
      if (!submitted) {
        REXAPU_ERROR("SDL_PutAudioStreamData() failed: {}", SDL_GetError());
        break;
      }

      credits_released += driver->ReleasePacedCredits(1);
      if (stats_enabled) {
        driver->stats_frames_++;
      }
      additional_amount -= len;
    }
  }

  if (stats_enabled) {
    const uint64_t now_ns = AudioNowNs();
    const uint64_t window_ns = now_ns - driver->stats_window_start_ns_;
    if (window_ns >= 5000000000ull) {
      const double window_s = double(window_ns) * 1e-9;
      REXAPU_INFO(
          "Audio stats ({:.1f}s): callbacks={} frames={} ({:.1f}/s, real-time={:.1f}/s) "
          "silence_chunks={} queue_depth={}..{} deferred_credits={} allowance={:.1f} "
          "max_callback_gap={}ms",
          window_s, driver->stats_callbacks_, driver->stats_frames_,
          double(driver->stats_frames_) / window_s,
          double(frame_frequency_) / double(channel_samples_), driver->stats_silence_chunks_,
          driver->stats_queue_min_ == SIZE_MAX ? 0 : driver->stats_queue_min_,
          driver->stats_queue_max_, driver->pace_deferred_credits_,
          driver->pace_allowance_frames_, driver->stats_max_callback_gap_ns_ / 1000000ull);
      {
        const uint32_t subs = driver->stats_mix_submits_.exchange(0, std::memory_order_relaxed);
        const uint32_t sil = driver->stats_mix_silent_.exchange(0, std::memory_order_relaxed);
        const uint32_t gaps = driver->stats_mix_gaps_.exchange(0, std::memory_order_relaxed);
        const uint32_t shrt = driver->stats_mix_gaps_short_.exchange(0, std::memory_order_relaxed);
        REXAPU_INFO(
            "Guest mix ({:.1f}s): submits={} all-silent={} ({:.1f}%) gaps={} of which "
            "short(1-3 frames, 5-16ms)={}",
            window_s, subs, sil, subs ? double(sil) * 100.0 / double(subs) : 0.0, gaps, shrt);
      }
      driver->stats_window_start_ns_ = now_ns;
      driver->stats_callbacks_ = 0;
      driver->stats_frames_ = 0;
      driver->stats_silence_chunks_ = 0;
      driver->stats_queue_min_ = SIZE_MAX;
      driver->stats_queue_max_ = 0;
      driver->stats_max_callback_gap_ns_ = 0;
    }
  }

  SDL_stack_free(data);
}

uint64_t SDLAudioDriver::ReleasePacedCredits(uint32_t new_credits) {
  pace_deferred_credits_ += new_credits;
  if (!pace_deferred_credits_) {
    return 0;
  }
  uint64_t releasable = pace_deferred_credits_;
  if (REXCVAR_GET(audio_realtime_credit_pacing)) {
    const uint64_t now_ns = AudioNowNs();
    if (pace_last_ns_) {
      // 1% above real time so a device clock running slightly faster than the
      // host clock can't slowly drain the pipeline; the allowance cap keeps
      // catch-up bursts after pauses or stalls to a fraction of the guest's
      // credit pool instead of an unbounded replay.
      pace_allowance_frames_ += double(now_ns - pace_last_ns_) * 1e-9 *
                                (double(frame_frequency_) / double(channel_samples_)) * 1.01;
    }
    pace_last_ns_ = now_ns;
    // The bank must cover the largest burst a HEALTHY device consumes in one
    // callback cluster, or steady-state playback is throttled below real time
    // (the guest audio clock slows down and the queue underruns into
    // interleaved 5.3ms silence chunks - reported as "robotic"/"slowed down"
    // audio). PipeWire fires the callback once per graph quantum, which
    // force-quantum / Bluetooth / HDMI sinks can raise to 8192 device frames
    // (~170ms = 32 guest frames); loaded low-spec machines can delay the
    // audio thread similarly. 64 frames covers those with margin. Runaway
    // devices are still bounded by the 1.01x real-time accrual above - the
    // bank only sizes the transient catch-up burst after a stall (<=340ms of
    // guest audio clock, and the release is further clamped by the credit
    // pool depth).
    constexpr double kMaxBankedFrames = 64.0;
    pace_allowance_frames_ = std::min(pace_allowance_frames_, kMaxBankedFrames);
    releasable = std::min(releasable, uint64_t(pace_allowance_frames_));
  }
  if (releasable) {
    auto ret = semaphore_->Release(int(releasable), nullptr);
    assert_true(ret);
    if (!ret) {
      return 0;
    }
    pace_deferred_credits_ -= releasable;
    pace_allowance_frames_ -= double(releasable);
    if (pace_allowance_frames_ < 0.0) {
      pace_allowance_frames_ = 0.0;
    }
  }
  return releasable;
}

}  // namespace rex::audio::sdl
