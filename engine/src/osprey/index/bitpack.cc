#include "osprey/index/bitpack.h"

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <utility>

#include "absl/log/check.h"

namespace osprey::index {
namespace {

static_assert(std::endian::native == std::endian::little,
              "packed blocks are read with native loads; a big-endian port must byte-swap");

constexpr size_t kGroup = 32;

uint32_t LoadWord(const uint8_t* in) {
  uint32_t word = 0;
  std::memcpy(&word, in, sizeof(word));
  return word;
}

// Value kIndex of a group of 32 starts at bit kIndex * kWidth; a value that straddles two
// 32-bit words takes its high bits from the next one. Making the index a template argument turns
// every offset and the straddle test into constants, which measured 1.7 times faster than a
// loop the optimiser did not fully unroll.
template <int kWidth, int kIndex>
uint32_t UnpackOne(const uint8_t* in) {
  constexpr int kBit = kIndex * kWidth;
  constexpr uint32_t kMask = kWidth == 32 ? ~0U : (1U << kWidth) - 1;
  const uint64_t low = LoadWord(in + (size_t{4} * (kBit / 32))) >> (kBit % 32);
  if constexpr ((kBit % 32) + kWidth > 32) {
    const uint64_t high = static_cast<uint64_t>(LoadWord(in + (size_t{4} * ((kBit / 32) + 1))))
                          << (32 - (kBit % 32));
    return static_cast<uint32_t>(low | high) & kMask;
  } else {
    return static_cast<uint32_t>(low) & kMask;
  }
}

template <int kWidth, int... kIndices>
void UnpackGroup(const uint8_t* in, uint32_t* out,
                 std::integer_sequence<int, kIndices...> /*indices*/) {
  ((out[kIndices] = UnpackOne<kWidth, kIndices>(in)), ...);
}

template <int kWidth>
void UnpackWidth(const uint8_t* in, uint32_t* out) {
  if constexpr (kWidth == 0) {
    std::memset(out, 0, kBlockSize * sizeof(uint32_t));
  } else {
    for (size_t group = 0; group < kBlockSize / kGroup; ++group) {
      UnpackGroup<kWidth>(in + (group * kGroup * kWidth / 8), out + (group * kGroup),
                          std::make_integer_sequence<int, kGroup>{});
    }
  }
}

using Unpacker = void (*)(const uint8_t*, uint32_t*);

template <int... kWidths>
constexpr std::array<Unpacker, sizeof...(kWidths)> MakeUnpackers(
    std::integer_sequence<int, kWidths...> /*widths*/) {
  return {&UnpackWidth<kWidths>...};
}

constexpr std::array<Unpacker, 33> kUnpackers =
    MakeUnpackers(std::make_integer_sequence<int, 33>{});

}  // namespace

int MaxBitWidth(std::span<const uint32_t, kBlockSize> values) {
  uint32_t all = 0;
  for (const uint32_t value : values) {
    all |= value;
  }
  return std::bit_width(all);
}

void PackBlock(std::span<const uint32_t, kBlockSize> values, int width, std::string& out) {
  DCHECK(width >= 0 && width <= 32);
  DCHECK_LE(MaxBitWidth(values), width);
  std::array<uint32_t, (kBlockSize / 32 * 32) + 1> words{};
  for (size_t i = 0; i < kBlockSize; ++i) {
    const size_t bit = i * static_cast<size_t>(width);
    const uint64_t shifted = static_cast<uint64_t>(values[i]) << (bit % 32);
    words[bit / 32] |= static_cast<uint32_t>(shifted);
    words[(bit / 32) + 1] |= static_cast<uint32_t>(shifted >> 32);
  }
  out.append(reinterpret_cast<const char*>(words.data()), PackedBytes(width));
}

void UnpackBlock(int width, const uint8_t* in, std::span<uint32_t, kBlockSize> out) {
  CHECK(width >= 0 && width <= 32) << "bit width " << width;
  kUnpackers[static_cast<size_t>(width)](in, out.data());
}

}  // namespace osprey::index
