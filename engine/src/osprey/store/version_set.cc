#include "osprey/store/version_set.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/filename.h"
#include "osprey/store/log_reader.h"
#include "osprey/store/log_writer.h"
#include "osprey/store/version_edit.h"

namespace osprey::store {
namespace {

bool SmallestBefore(const FileMetaData& a, const FileMetaData& b) {
  return InternalKeyComparator{}(a.smallest, b.smallest) < 0;
}

absl::StatusOr<std::string> ReadWholeFile(Env& env, const std::string& path) {
  absl::StatusOr<std::unique_ptr<SequentialFile>> file = env.NewSequentialFile(path);
  if (!file.ok()) {
    return file.status();
  }
  std::string contents;
  std::string scratch(4096, '\0');
  while (true) {
    const absl::StatusOr<std::string_view> chunk = (*file)->Read(scratch.size(), scratch.data());
    if (!chunk.ok()) {
      return chunk.status();
    }
    if (chunk->empty()) {
      return contents;
    }
    contents.append(*chunk);
  }
}

// The edit that recreates `version` and the counters from nothing.
VersionEdit SnapshotEdit(const Version& version, uint64_t log_number, uint64_t next_file_number,
                         SequenceNumber last_sequence,
                         const std::array<std::string, kNumLevels>& compact_pointers) {
  VersionEdit edit;
  edit.log_number = log_number;
  edit.next_file_number = next_file_number;
  edit.last_sequence = last_sequence;
  for (int level = 0; level < kNumLevels; ++level) {
    if (!compact_pointers[level].empty()) {
      edit.compact_pointers.emplace_back(level, compact_pointers[level]);
    }
    for (const FileMetaData& file : version.Files(level)) {
      edit.new_files.emplace_back(level, file);
    }
  }
  return edit;
}

}  // namespace

uint64_t Version::LevelBytes(int level) const {
  uint64_t total = 0;
  for (const FileMetaData& file : files_[level]) {
    total += file.size;
  }
  return total;
}

void VersionSet::MarkFileNumberUsed(uint64_t number) {
  next_file_number_ = std::max(next_file_number_, number + 1);
}

absl::StatusOr<std::shared_ptr<Version>> VersionSet::Apply(const Version& base,
                                                           const VersionEdit& edit) {
  auto next = std::make_shared<Version>(base);
  for (const auto& [level, number] : edit.deleted_files) {
    std::erase_if(next->files_[level],
                  [number](const FileMetaData& file) { return file.number == number; });
  }
  for (const auto& [level, file] : edit.new_files) {
    next->files_[level].push_back(file);
  }
  std::ranges::sort(next->files_[0], {}, &FileMetaData::number);
  for (int level = 1; level < kNumLevels; ++level) {
    std::vector<FileMetaData>& files = next->files_[level];
    std::ranges::sort(files, SmallestBefore);
    for (size_t i = 1; i < files.size(); ++i) {
      // Overlap below level 0 would make a point lookup ambiguous; it can only come from a bug.
      if (InternalKeyComparator{}(files[i - 1].largest, files[i].smallest) >= 0) {
        return absl::InternalError(absl::StrCat("files overlap in level ", level));
      }
    }
  }
  return next;
}

void VersionSet::Install(std::shared_ptr<const Version> version) {
  current_ = std::move(version);
  versions_.push_back(current_);
}

absl::Status VersionSet::StartManifest() {
  const uint64_t number = NewFileNumber();
  absl::StatusOr<std::unique_ptr<WritableFile>> file =
      env_->NewWritableFile(ManifestFileName(dir_, number));
  if (!file.ok()) {
    return file.status();
  }
  auto writer = std::make_unique<LogWriter>(*std::move(file));
  std::string record;
  SnapshotEdit().EncodeTo(record);
  if (absl::Status status = writer->AddRecord(record); !status.ok()) {
    return status;
  }
  if (absl::Status status = writer->Sync(); !status.ok()) {
    return status;
  }
  if (absl::Status status = SetCurrentFile(*env_, dir_, number); !status.ok()) {
    return status;
  }
  manifest_ = std::move(writer);
  manifest_number_ = number;
  return absl::OkStatus();
}

absl::Status VersionSet::LogAndApply(const VersionEdit& edit) {
  VersionEdit complete = edit;
  // Counters carried by the edit advance ours; the record then stores the combined values.
  if (complete.log_number.has_value()) {
    log_number_ = *complete.log_number;
  }
  if (complete.last_sequence.has_value()) {
    last_sequence_ = std::max(last_sequence_, *complete.last_sequence);
  }
  if (const std::optional<uint64_t> next = complete.next_file_number;
      next.has_value() && *next > 0) {
    MarkFileNumberUsed(*next - 1);
  }
  if (manifest_ == nullptr) {
    if (absl::Status status = StartManifest(); !status.ok()) {
      return status;
    }
  }
  complete.log_number = log_number_;
  complete.next_file_number = next_file_number_;
  complete.last_sequence = last_sequence_;
  absl::StatusOr<std::shared_ptr<Version>> next = Apply(*current_, complete);
  if (!next.ok()) {
    return next.status();
  }
  std::string record;
  complete.EncodeTo(record);
  if (absl::Status status = manifest_->AddRecord(record); !status.ok()) {
    return status;
  }
  // The edit must be durable before any reader can see the version it produces.
  if (absl::Status status = manifest_->Sync(); !status.ok()) {
    return status;
  }
  for (const auto& [level, key] : complete.compact_pointers) {
    compact_pointers_[level] = key;
  }
  Install(*std::move(next));
  return absl::OkStatus();
}

absl::Status VersionSet::Recover(bool create_if_missing) {
  if (!env_->FileExists(CurrentFileName(dir_))) {
    if (!create_if_missing) {
      return absl::NotFoundError(absl::StrCat(dir_, ": no database (CURRENT is missing)"));
    }
    Install(std::make_shared<Version>());
    return StartManifest();
  }
  absl::StatusOr<std::string> current = ReadWholeFile(*env_, CurrentFileName(dir_));
  if (!current.ok()) {
    return current.status();
  }
  uint64_t number = 0;
  if (!current->starts_with("MANIFEST-") || !current->ends_with("\n") ||
      !absl::SimpleAtoi(std::string_view(*current).substr(9, current->size() - 10), &number)) {
    return absl::DataLossError("CURRENT does not name a manifest");
  }
  absl::StatusOr<std::unique_ptr<SequentialFile>> file =
      env_->NewSequentialFile(ManifestFileName(dir_, number));
  if (!file.ok()) {
    return file.status();
  }
  LogReader reader(*std::move(file));
  std::shared_ptr<Version> version = std::make_shared<Version>();
  bool any = false;
  while (true) {
    absl::StatusOr<std::optional<std::string>> record = reader.ReadRecord();
    if (!record.ok()) {
      return record.status();
    }
    if (!record->has_value()) {
      break;
    }
    absl::StatusOr<VersionEdit> edit = VersionEdit::Decode(**record);
    if (!edit.ok()) {
      return edit.status();
    }
    absl::StatusOr<std::shared_ptr<Version>> next = Apply(*version, *edit);
    if (!next.ok()) {
      return next.status();
    }
    version = *std::move(next);
    log_number_ = edit->log_number.value_or(log_number_);
    next_file_number_ = edit->next_file_number.value_or(next_file_number_);
    last_sequence_ = edit->last_sequence.value_or(last_sequence_);
    for (const auto& [level, key] : edit->compact_pointers) {
      compact_pointers_[level] = key;
    }
    any = true;
  }
  // Every edit is synced before it is used, so a crash can only cut the last one short. Anything
  // else means later edits would be dropped, and with them the files they name.
  if (reader.FoundDamage()) {
    return absl::DataLossError(absl::StrCat(ManifestFileName(dir_, number),
                                            ": damaged edit at offset ", reader.ValidEndOffset()));
  }
  if (!any) {
    return absl::DataLossError("manifest holds no complete edit");
  }
  MarkFileNumberUsed(number);
  for (int level = 0; level < kNumLevels; ++level) {
    for (const FileMetaData& file_meta : version->Files(level)) {
      MarkFileNumberUsed(file_meta.number);
    }
  }
  Install(std::move(version));
  // The next LogAndApply starts a fresh manifest, which replaces this one.
  manifest_.reset();
  return absl::OkStatus();
}

VersionEdit VersionSet::SnapshotEdit() const {
  return osprey::store::SnapshotEdit(*current_, log_number_, next_file_number_, last_sequence_,
                                     compact_pointers_);
}

std::set<uint64_t> VersionSet::LiveFiles() {
  std::erase_if(versions_, [](const std::weak_ptr<const Version>& v) { return v.expired(); });
  std::set<uint64_t> live;
  for (const std::weak_ptr<const Version>& weak : versions_) {
    if (const std::shared_ptr<const Version> version = weak.lock(); version != nullptr) {
      for (int level = 0; level < kNumLevels; ++level) {
        for (const FileMetaData& file : version->Files(level)) {
          live.insert(file.number);
        }
      }
    }
  }
  return live;
}

}  // namespace osprey::store
