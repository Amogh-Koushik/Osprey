#include "osprey/store/memtable.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "osprey/base/varint.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

// Entries are written by Add, so their encoding is trusted; a varint length takes at most ten
// bytes, which bounds how far the decoder may look.
std::string_view LengthPrefixedAt(const char* data, const char** end) {
  std::string_view input(data, kMaxVarint64Bytes);
  // Compared millions of times per second, so the Status-free decoder.
  const std::optional<uint64_t> length = TryConsumeVarint64(input);
  CHECK(length.has_value());
  const char* bytes = input.data();
  *end = bytes + *length;
  return {bytes, static_cast<size_t>(*length)};
}

std::string_view EntryKey(const char* entry) {
  const char* end = nullptr;
  return LengthPrefixedAt(entry, &end);
}

std::string_view EntryValue(const char* entry) {
  const char* key_end = nullptr;
  LengthPrefixedAt(entry, &key_end);
  const char* value_end = nullptr;
  return LengthPrefixedAt(key_end, &value_end);
}

void AppendEntry(std::string_view internal_key, std::string_view value, std::string& out) {
  AppendVarint64(internal_key.size(), out);
  out.append(internal_key);
  AppendVarint64(value.size(), out);
  out.append(value);
}

}  // namespace

int MemTableEntryOrder::operator()(const char* a, const char* b) const {
  return InternalKeyComparator{}(EntryKey(a), EntryKey(b));
}

void MemTable::Add(SequenceNumber sequence, ValueType type, std::string_view key,
                   std::string_view value) {
  std::string internal_key;
  AppendInternalKey(key, sequence, type, internal_key);
  std::string entry;
  AppendEntry(internal_key, value, entry);
  char* memory = arena_.Allocate(entry.size());
  std::ranges::copy(entry, memory);
  table_.Insert(memory);
}

std::optional<MemTable::Lookup> MemTable::Get(std::string_view user_key,
                                              SequenceNumber snapshot) const {
  // kValue is the larger type, so (key, snapshot, kValue) sorts before every version visible at
  // `snapshot` and after every newer one.
  std::string target_key;
  AppendInternalKey(user_key, snapshot, ValueType::kValue, target_key);
  std::string target;
  AppendEntry(target_key, "", target);
  Table::Iterator it(&table_);
  it.Seek(target.data());
  if (!it.Valid()) {
    return std::nullopt;
  }
  const absl::StatusOr<ParsedInternalKey> found = ParseInternalKey(EntryKey(it.CurrentKey()));
  CHECK_OK(found.status());
  if (found->user_key != user_key) {
    return std::nullopt;
  }
  if (found->type == ValueType::kDeletion) {
    return Lookup{.deleted = true, .value = {}};
  }
  return Lookup{.deleted = false, .value = std::string(EntryValue(it.CurrentKey()))};
}

bool MemTable::Empty() const { return !Iterator(this).Valid(); }

void MemTable::Iterator::Seek(std::string_view internal_key) {
  seek_entry_.clear();
  AppendEntry(internal_key, "", seek_entry_);
  it_.Seek(seek_entry_.data());
}

std::string_view MemTable::Iterator::InternalKey() const { return EntryKey(it_.CurrentKey()); }

std::string_view MemTable::Iterator::Value() const { return EntryValue(it_.CurrentKey()); }

}  // namespace osprey::store
