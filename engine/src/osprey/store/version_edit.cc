#include "osprey/store/version_edit.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/base/coding.h"
#include "osprey/base/varint.h"

namespace osprey::store {
namespace {

// Field tags; part of the manifest format, so values never change meaning.
enum class Tag : uint8_t {
  kLogNumber = 1,
  kNextFileNumber = 2,
  kLastSequence = 3,
  kCompactPointer = 4,
  kDeletedFile = 5,
  kNewFile = 6,
};

void AppendTag(Tag tag, std::string& out) { AppendVarint64(static_cast<uint64_t>(tag), out); }

absl::StatusOr<int> ConsumeLevel(std::string_view& input) {
  const absl::StatusOr<uint64_t> level = ConsumeVarint64(input);
  if (!level.ok()) {
    return level.status();
  }
  if (*level >= kNumLevels) {
    return absl::DataLossError("version edit names a level out of range");
  }
  return static_cast<int>(*level);
}

absl::Status DecodeCounter(std::string_view& input, std::optional<uint64_t>& field) {
  const absl::StatusOr<uint64_t> value = ConsumeVarint64(input);
  if (!value.ok()) {
    return value.status();
  }
  field = *value;
  return absl::OkStatus();
}

absl::Status DecodeCompactPointer(std::string_view& input, VersionEdit& edit) {
  const absl::StatusOr<int> level = ConsumeLevel(input);
  if (!level.ok()) {
    return level.status();
  }
  const absl::StatusOr<std::string_view> key = ConsumeLengthPrefixed(input);
  if (!key.ok()) {
    return key.status();
  }
  edit.compact_pointers.emplace_back(*level, std::string(*key));
  return absl::OkStatus();
}

absl::Status DecodeDeletedFile(std::string_view& input, VersionEdit& edit) {
  const absl::StatusOr<int> level = ConsumeLevel(input);
  if (!level.ok()) {
    return level.status();
  }
  const absl::StatusOr<uint64_t> number = ConsumeVarint64(input);
  if (!number.ok()) {
    return number.status();
  }
  edit.deleted_files.emplace(*level, *number);
  return absl::OkStatus();
}

absl::Status DecodeNewFile(std::string_view& input, VersionEdit& edit) {
  const absl::StatusOr<int> level = ConsumeLevel(input);
  if (!level.ok()) {
    return level.status();
  }
  FileMetaData file;
  for (uint64_t* field : {&file.number, &file.size}) {
    const absl::StatusOr<uint64_t> value = ConsumeVarint64(input);
    if (!value.ok()) {
      return value.status();
    }
    *field = *value;
  }
  for (std::string* field : {&file.smallest, &file.largest}) {
    const absl::StatusOr<std::string_view> key = ConsumeLengthPrefixed(input);
    if (!key.ok()) {
      return key.status();
    }
    field->assign(*key);
  }
  edit.new_files.emplace_back(*level, std::move(file));
  return absl::OkStatus();
}

absl::Status DecodeField(uint64_t tag, std::string_view& input, VersionEdit& edit) {
  switch (static_cast<Tag>(tag)) {
    case Tag::kLogNumber:
      return DecodeCounter(input, edit.log_number);
    case Tag::kNextFileNumber:
      return DecodeCounter(input, edit.next_file_number);
    case Tag::kLastSequence:
      return DecodeCounter(input, edit.last_sequence);
    case Tag::kCompactPointer:
      return DecodeCompactPointer(input, edit);
    case Tag::kDeletedFile:
      return DecodeDeletedFile(input, edit);
    case Tag::kNewFile:
      return DecodeNewFile(input, edit);
  }
  return absl::DataLossError("version edit has an unknown field tag");
}

}  // namespace

void VersionEdit::EncodeTo(std::string& out) const {
  if (log_number.has_value()) {
    AppendTag(Tag::kLogNumber, out);
    AppendVarint64(*log_number, out);
  }
  if (next_file_number.has_value()) {
    AppendTag(Tag::kNextFileNumber, out);
    AppendVarint64(*next_file_number, out);
  }
  if (last_sequence.has_value()) {
    AppendTag(Tag::kLastSequence, out);
    AppendVarint64(*last_sequence, out);
  }
  for (const auto& [level, key] : compact_pointers) {
    AppendTag(Tag::kCompactPointer, out);
    AppendVarint64(level, out);
    AppendLengthPrefixed(key, out);
  }
  for (const auto& [level, number] : deleted_files) {
    AppendTag(Tag::kDeletedFile, out);
    AppendVarint64(level, out);
    AppendVarint64(number, out);
  }
  for (const auto& [level, file] : new_files) {
    AppendTag(Tag::kNewFile, out);
    AppendVarint64(level, out);
    AppendVarint64(file.number, out);
    AppendVarint64(file.size, out);
    AppendLengthPrefixed(file.smallest, out);
    AppendLengthPrefixed(file.largest, out);
  }
}

absl::StatusOr<VersionEdit> VersionEdit::Decode(std::string_view input) {
  VersionEdit edit;
  while (!input.empty()) {
    const absl::StatusOr<uint64_t> tag = ConsumeVarint64(input);
    if (!tag.ok()) {
      return tag.status();
    }
    if (*tag == 0 || *tag > static_cast<uint64_t>(Tag::kNewFile)) {
      return absl::DataLossError("version edit has an unknown field tag");
    }
    if (absl::Status status = DecodeField(*tag, input, edit); !status.ok()) {
      return status;
    }
  }
  return edit;
}

}  // namespace osprey::store
