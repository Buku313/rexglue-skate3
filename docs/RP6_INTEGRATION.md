# Andrew-to-Buku Android runtime integration

Credit for the imported compatibility work belongs to **Andrew Nakas
(@andrewnakas) and contributors to his Skate 3 Android, engine, and runtime
projects**. This contribution adapts that work to Buku313's runtime fork and
records the integration corrections and tests. Existing ReXGlue/Xenia and other
file attribution is retained.

## Provenance

- Andrew runtime source snapshot: [andrewnakas/rexglue-skate3 at
  a5c66d59b10bc1468685efec5ed55d2de0322251](https://github.com/andrewnakas/rexglue-skate3/tree/a5c66d59b10bc1468685efec5ed55d2de0322251).
- Buku Android runtime base:
  `004344c6f4e0f265a1492ca292b484bb530f09ff` on `android-arm64`.
- App integration: [AlanConstantino/Skate3-Mobile,
  fix/rp6-audio-rendering](https://github.com/AlanConstantino/Skate3-Mobile/tree/fix/rp6-audio-rendering).

The imported snapshot is an inspected source reference, not a claim that it
reproduces Andrew's published v0.1.19 APK byte for byte. Commits made while
integrating the snapshot identify the source work in their descriptions; they
do not claim original authorship of Andrew's fixes.

## Included changes

- Matching packed Vulkan descriptor layout, SPIR-V remapping, and binding calls;
  format support, GPU-resource lifetime, and presenter fixes.
- XMA packet and loop boundaries, playback-context updates, continuous decoding,
  callback pacing, and scalar surround-to-stereo channel correction.
- Atomic suspended-thread startup, multi-wait notification, Android placement,
  stack reservation, module-local XEX cleanup, overlap-safe copies, and complete
  host file I/O.
- Android surface/dialog lifecycle, settings persistence, input discovery, and
  supporting diagnostics needed by the combined app.

Integration-specific corrections restore multi-wait notification at natural
thread exit, bound BitStream reads at packet ends, join the Vulkan cache writer
at shutdown, and fully drain retired resources at final cleanup. Buku's Android
memory protections and Qualcomm sparse-memory workaround remain in place.

## Combined validation

These runtime changes must be tested with the matching app changes. The app
repository contains portable checks in `tests/rp6/` for startup, audio, shader
layouts, file I/O, and game-side audio guards. They pass with host ASAN/UBSAN;
their adapters and limitations are described there. The Android native build,
APK assembly, lint, library packaging, and ELF alignment checks also passed.

Alan tested the combined AV3 APK on a 12 GB Retroid Pocket 6 and reported that
the earlier startup, crash, graphical, and audio problems were resolved in his
testing. That is user-reported device validation, not a frame-rate measurement
or proof of long-session stability on every device.

The app PR is the central discussion for this contribution. No separate runtime
PR is assumed. Before the app is merged, the maintainer must incorporate the
runtime commits into the runtime repository and retain or update the app's
pinned runtime revision accordingly. The two components are one tested
integration even though they are stored in separate Git repositories.
