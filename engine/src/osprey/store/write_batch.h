#ifndef OSPREY_STORE_WRITE_BATCH_H_
#define OSPREY_STORE_WRITE_BATCH_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/base/coding.h"

namespace osprey::store {

// Stored in the low byte of every internal key's tag, so the values are part of the file format.
enum class ValueType : uint8_t { kDeletion = 0, kValue = 1 };

// An ordered list of puts and deletes applied atomically. Its serialized form is what the
// write-ahead log stores: sequence (fixed64), count (fixed32), then per record a type byte, a
// length-prefixed key and, for puts, a length-prefixed value. The sequence number of the first
// record is set by the database when the batch is written. Not thread-safe.
class WriteBatch {
 public:
  // Sequence number (8 bytes) and record count (4 bytes) before the records.
  static constexpr size_t kHeaderBytes = 12;

  WriteBatch();

  void Put(std::string_view key, std::string_view value);
  void Delete(std::string_view key);
  void Clear();
  // Adds `other`'s records after this batch's own, keeping this batch's sequence number.
  void Append(const WriteBatch& other);

  [[nodiscard]] uint32_t Count() const;
  [[nodiscard]] uint64_t Sequence() const;
  void SetSequence(uint64_t sequence);
  [[nodiscard]] std::string_view Contents() const { return rep_; }

  // Validates serialized contents, for example a record read back from the log.
  [[nodiscard]] static absl::StatusOr<WriteBatch> FromContents(std::string contents);

  // Calls visit(type, key, value) for each record in order; value is empty for deletes.
  template <typename Visitor>
  [[nodiscard]] absl::Status ForEach(Visitor visit) const;

 private:
  void SetCount(uint32_t count);

  std::string rep_;
};

template <typename Visitor>
absl::Status WriteBatch::ForEach(Visitor visit) const {
  if (rep_.size() < kHeaderBytes) {
    return absl::DataLossError("write batch shorter than its header");
  }
  std::string_view input(rep_);
  input.remove_prefix(kHeaderBytes);
  uint32_t seen = 0;
  while (!input.empty()) {
    const auto type = static_cast<ValueType>(input.front());
    input.remove_prefix(1);
    absl::StatusOr<std::string_view> key = ConsumeLengthPrefixed(input);
    if (!key.ok()) {
      return key.status();
    }
    std::string_view value;
    if (type == ValueType::kValue) {
      absl::StatusOr<std::string_view> stored = ConsumeLengthPrefixed(input);
      if (!stored.ok()) {
        return stored.status();
      }
      value = *stored;
    } else if (type != ValueType::kDeletion) {
      return absl::DataLossError("write batch record has an unknown type");
    }
    visit(type, *key, value);
    ++seen;
  }
  if (seen != Count()) {
    return absl::DataLossError("write batch count does not match its records");
  }
  return absl::OkStatus();
}

}  // namespace osprey::store

#endif  // OSPREY_STORE_WRITE_BATCH_H_
