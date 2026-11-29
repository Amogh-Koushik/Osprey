#include "osprey/store/write_batch.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/base/coding.h"

namespace osprey::store {

WriteBatch::WriteBatch() : rep_(kHeaderBytes, '\0') {}

void WriteBatch::Put(std::string_view key, std::string_view value) {
  SetCount(Count() + 1);
  rep_.push_back(static_cast<char>(ValueType::kValue));
  AppendLengthPrefixed(key, rep_);
  AppendLengthPrefixed(value, rep_);
}

void WriteBatch::Delete(std::string_view key) {
  SetCount(Count() + 1);
  rep_.push_back(static_cast<char>(ValueType::kDeletion));
  AppendLengthPrefixed(key, rep_);
}

void WriteBatch::Clear() { rep_.assign(kHeaderBytes, '\0'); }

void WriteBatch::Append(const WriteBatch& other) {
  SetCount(Count() + other.Count());
  rep_.append(other.rep_, kHeaderBytes);
}

uint32_t WriteBatch::Count() const { return DecodeFixed32(rep_.data() + 8); }

uint64_t WriteBatch::Sequence() const { return DecodeFixed64(rep_.data()); }

void WriteBatch::SetSequence(uint64_t sequence) {
  std::string encoded;
  AppendFixed64(sequence, encoded);
  rep_.replace(0, encoded.size(), encoded);
}

void WriteBatch::SetCount(uint32_t count) {
  std::string encoded;
  AppendFixed32(count, encoded);
  rep_.replace(8, encoded.size(), encoded);
}

absl::StatusOr<WriteBatch> WriteBatch::FromContents(std::string contents) {
  WriteBatch batch;
  batch.rep_ = std::move(contents);
  if (absl::Status status = batch.ForEach([](ValueType, std::string_view, std::string_view) {});
      !status.ok()) {
    return status;
  }
  return batch;
}

}  // namespace osprey::store
