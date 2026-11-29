#include "osprey/store/dbformat.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/base/coding.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

uint64_t Tag(std::string_view internal_key) {
  return DecodeBigEndian64(internal_key.data() + internal_key.size() - kTagBytes);
}

}  // namespace

void AppendInternalKey(std::string_view user_key, SequenceNumber sequence, ValueType type,
                       std::string& out) {
  out.append(user_key);
  AppendBigEndian64((sequence << 8) | static_cast<uint8_t>(type), out);
}

absl::StatusOr<ParsedInternalKey> ParseInternalKey(std::string_view internal_key) {
  if (internal_key.size() < kTagBytes) {
    return absl::DataLossError("internal key shorter than its tag");
  }
  const uint64_t tag = Tag(internal_key);
  const auto type = static_cast<ValueType>(tag & 0xff);
  if (type != ValueType::kValue && type != ValueType::kDeletion) {
    return absl::DataLossError("internal key has an unknown value type");
  }
  return ParsedInternalKey{
      .user_key = ExtractUserKey(internal_key), .sequence = tag >> 8, .type = type};
}

int InternalKeyComparator::operator()(std::string_view a, std::string_view b) const {
  if (const int by_user_key = ExtractUserKey(a).compare(ExtractUserKey(b)); by_user_key != 0) {
    return by_user_key;
  }
  const uint64_t tag_a = Tag(a);
  const uint64_t tag_b = Tag(b);
  if (tag_a > tag_b) {
    return -1;
  }
  return tag_a < tag_b ? 1 : 0;
}

}  // namespace osprey::store
