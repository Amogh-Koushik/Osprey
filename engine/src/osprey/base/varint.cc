#include "osprey/base/varint.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace osprey {
namespace {

constexpr uint8_t kContinuationBit = 0x80;
constexpr uint8_t kPayloadMask = 0x7f;
constexpr int kPayloadBits = 7;

}  // namespace

void AppendVarint64(uint64_t value, std::string& out) {
  while (value >= kContinuationBit) {
    out.push_back(static_cast<char>((value & kPayloadMask) | kContinuationBit));
    value >>= kPayloadBits;
  }
  out.push_back(static_cast<char>(value));
}

size_t Varint64Length(uint64_t value) {
  const auto significant_bits = static_cast<size_t>(std::bit_width(value));
  // Zero has no significant bits but still takes one byte.
  return significant_bits == 0 ? 1 : (significant_bits + kPayloadBits - 1) / kPayloadBits;
}

namespace varint_internal {

std::optional<uint64_t> TryConsumeMultiByte(std::string_view& input) {
  uint64_t value = 0;
  const size_t limit = std::min(input.size(), kMaxVarint64Bytes);
  for (size_t i = 0; i < limit; ++i) {
    const auto byte = static_cast<uint8_t>(input[i]);
    const uint64_t payload = byte & kPayloadMask;
    // The tenth byte lands at bit 63, so only its lowest payload bit fits in a uint64_t.
    if (i == kMaxVarint64Bytes - 1 && payload > 1) {
      return std::nullopt;
    }
    value |= payload << (kPayloadBits * i);
    if ((byte & kContinuationBit) == 0) {
      input.remove_prefix(i + 1);
      return value;
    }
  }
  return std::nullopt;
}

}  // namespace varint_internal

absl::StatusOr<uint64_t> ConsumeVarint64(std::string_view& input) {
  if (const std::optional<uint64_t> value = TryConsumeVarint64(input); value.has_value()) {
    return *value;
  }
  // Say why, for the error message; the decode has already failed.
  const size_t limit = std::min(input.size(), kMaxVarint64Bytes);
  for (size_t i = 0; i < limit; ++i) {
    if (i == kMaxVarint64Bytes - 1 && (static_cast<uint8_t>(input[i]) & kPayloadMask) > 1) {
      return absl::DataLossError("varint overflows 64 bits");
    }
  }
  if (input.size() >= kMaxVarint64Bytes) {
    return absl::DataLossError("varint is longer than ten bytes");
  }
  return absl::DataLossError("truncated varint");
}

}  // namespace osprey
