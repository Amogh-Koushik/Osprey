#ifndef OSPREY_BASE_VARINT_H_
#define OSPREY_BASE_VARINT_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace osprey {

// A uint64_t has 64 significant bits and each byte carries seven, so ten bytes suffice.
inline constexpr size_t kMaxVarint64Bytes = 10;

// Appends `value` as a LEB128 varint: seven bits per byte, least significant group first, with the
// high bit of a byte set when another byte follows.
void AppendVarint64(uint64_t value, std::string& out);

// Returns the number of bytes AppendVarint64 writes for `value`.
size_t Varint64Length(uint64_t value);

// Decodes one varint from the front of `input` and advances `input` past it. Returns a DataLoss
// error and leaves `input` unchanged when the bytes are truncated, run past ten bytes, or encode a
// value above 2^64 - 1.
[[nodiscard]] absl::StatusOr<uint64_t> ConsumeVarint64(std::string_view& input);

}  // namespace osprey

#endif  // OSPREY_BASE_VARINT_H_
