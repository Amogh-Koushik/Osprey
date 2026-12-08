#ifndef OSPREY_BASE_CODING_H_
#define OSPREY_BASE_CODING_H_

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace osprey {

// Fixed-width integers inside file formats are little-endian, the CPU's own order (x86-64), so
// encoding is a plain copy.
void AppendFixed32(uint32_t value, std::string& out);
void AppendFixed64(uint64_t value, std::string& out);
// Inline: block readers call these for every restart point they look at.
inline uint32_t DecodeFixed32(const char* bytes) {
  uint32_t value = 0;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}
inline uint64_t DecodeFixed64(const char* bytes) {
  uint64_t value = 0;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}

// Big-endian, so that encoded integers sort as bytes in numeric order (keys and key tags).
void AppendBigEndian64(uint64_t value, std::string& out);
uint64_t DecodeBigEndian64(const char* bytes);

// A varint length followed by that many bytes.
void AppendLengthPrefixed(std::string_view value, std::string& out);

// Reads a length-prefixed string from the front of `input` and advances past it; on DataLoss
// `input` is unchanged. The result points into `input`'s buffer.
[[nodiscard]] absl::StatusOr<std::string_view> ConsumeLengthPrefixed(std::string_view& input);

}  // namespace osprey

#endif  // OSPREY_BASE_CODING_H_
