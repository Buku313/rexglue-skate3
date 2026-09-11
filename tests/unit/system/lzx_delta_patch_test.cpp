#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <rex/system/lzx.h>
#include <rex/system/util/xex2_info.h>

namespace {

std::vector<uint8_t> MakeImage(size_t size) {
  std::vector<uint8_t> image(size);
  uint32_t state = 0x12345678;
  for (auto& byte : image) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    byte = static_cast<uint8_t>(state);
  }
  return image;
}

constexpr size_t kPatchHeaderSize = offsetof(rex::xex2_delta_patch, patch_data);
static_assert(kPatchHeaderSize == 12);

}  // namespace

TEST_CASE("LZX delta copy records preserve overlapping source bytes", "[system][lzx]") {
  const auto length =
      GENERATE(1u, 8u, 63u, 64u, 127u, 128u, 129u, 255u, 256u, 511u, 512u, 1024u, 4096u, 65535u);
  const auto displacement = GENERATE(-257, -129, -1, 0, 1, 129, 257);
  const uint32_t source = 512;
  const uint32_t target = static_cast<uint32_t>(static_cast<int>(source) + displacement);
  auto image = MakeImage(source + length + 1024);
  auto expected = image;
  // Read from a separate snapshot so the oracle never copies overlapping ranges.
  std::copy_n(image.begin() + source, length, expected.begin() + target);

  rex::xex2_delta_patch patch{};
  patch.old_addr = source;
  patch.new_addr = target;
  patch.uncompressed_len = static_cast<uint16_t>(length);
  patch.compressed_len = 1;

  CAPTURE(length, displacement);
  REQUIRE(lzxdelta_apply_patch(&patch, kPatchHeaderSize, 32768, image.data()) == 0);
  CHECK(image == expected);
}

TEST_CASE("LZX delta records execute in order and stop at the terminator", "[system][lzx]") {
  auto image = MakeImage(2048);
  auto expected = image;
  std::copy_n(image.begin() + 64, 512, expected.begin() + 65);
  std::fill_n(expected.begin() + 200, 37, 0);

  // Copy and zero-fill records have no payload, including when compressed_len
  // is the special value 1. The next record starts after the 12-byte header.
  alignas(rex::xex2_delta_patch) std::array<uint8_t, 4 * kPatchHeaderSize> records{};
  rex::xex2_delta_patch copy{};
  copy.old_addr = 64;
  copy.new_addr = 65;
  copy.uncompressed_len = 512;
  copy.compressed_len = 1;
  std::memcpy(records.data(), &copy, kPatchHeaderSize);
  rex::xex2_delta_patch zero{};
  zero.new_addr = 200;
  zero.uncompressed_len = 37;
  std::memcpy(records.data() + kPatchHeaderSize, &zero, kPatchHeaderSize);
  // The third header remains a terminator. This fourth header must be ignored.
  zero.new_addr = 900;
  std::memcpy(records.data() + 3 * kPatchHeaderSize, &zero, kPatchHeaderSize);

  REQUIRE(lzxdelta_apply_patch(reinterpret_cast<rex::xex2_delta_patch*>(records.data()),
                               records.size(), 32768, image.data()) == 0);
  CHECK(image == expected);
}

TEST_CASE("LZX delta copy accepts an empty range", "[system][lzx]") {
  auto image = MakeImage(64);
  const auto expected = image;
  rex::xex2_delta_patch patch{};
  patch.old_addr = 64;
  patch.new_addr = 64;
  patch.compressed_len = 1;
  REQUIRE(lzxdelta_apply_patch(&patch, kPatchHeaderSize, 32768, image.data()) == 0);
  CHECK(image == expected);
}
