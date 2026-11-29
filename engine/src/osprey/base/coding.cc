#include "osprey/base/coding.h"

#include <bit>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "absl/numeric/bits.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/base/varint.h"

namespace osprey {

static_assert(std::endian::native == std::endian::little,
              "file formats store fixed-width integers in the CPU's byte order");

void AppendFixed32(uint32_t value, std::string& out) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

void AppendFixed64(uint64_t value, std::string& out) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

uint32_t DecodeFixed32(const char* bytes) {
  uint32_t value = 0;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}

uint64_t DecodeFixed64(const char* bytes) {
  uint64_t value = 0;
  std::memcpy(&value, bytes, sizeof(value));
  return value;
}

void AppendBigEndian64(uint64_t value, std::string& out) {
  AppendFixed64(absl::byteswap(value), out);
}

uint64_t DecodeBigEndian64(const char* bytes) { return absl::byteswap(DecodeFixed64(bytes)); }

void AppendLengthPrefixed(std::string_view value, std::string& out) {
  AppendVarint64(value.size(), out);
  out.append(value);
}

absl::StatusOr<std::string_view> ConsumeLengthPrefixed(std::string_view& input) {
  std::string_view rest = input;
  absl::StatusOr<uint64_t> length = ConsumeVarint64(rest);
  if (!length.ok()) {
    return length.status();
  }
  if (*length > rest.size()) {
    return absl::DataLossError("length prefix runs past the end of the input");
  }
  const std::string_view value = rest.substr(0, *length);
  rest.remove_prefix(*length);
  input = rest;
  return value;
}

}  // namespace osprey
