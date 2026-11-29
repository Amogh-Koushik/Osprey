#ifndef OSPREY_STORE_DBFORMAT_H_
#define OSPREY_STORE_DBFORMAT_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {

using SequenceNumber = uint64_t;

// The tag packs the sequence into its top 56 bits and the type into the low 8.
inline constexpr SequenceNumber kMaxSequenceNumber = (uint64_t{1} << 56) - 1;
inline constexpr size_t kTagBytes = 8;

// An internal key is the user key followed by the tag, big-endian (decision 0071). Versions of
// one user key sort newest first, so a seek for (key, snapshot) lands on the newest version the
// snapshot can see.
struct ParsedInternalKey {
  std::string_view user_key;
  SequenceNumber sequence = 0;
  ValueType type = ValueType::kValue;
};

void AppendInternalKey(std::string_view user_key, SequenceNumber sequence, ValueType type,
                       std::string& out);
[[nodiscard]] absl::StatusOr<ParsedInternalKey> ParseInternalKey(std::string_view internal_key);

// `internal_key` must be at least kTagBytes long.
[[nodiscard]] inline std::string_view ExtractUserKey(std::string_view internal_key) {
  return internal_key.substr(0, internal_key.size() - kTagBytes);
}

// Orders internal keys by user key ascending (bytewise), then by tag descending.
struct InternalKeyComparator {
  int operator()(std::string_view a, std::string_view b) const;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_DBFORMAT_H_
