#include "osprey/store/compaction.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/filename.h"
#include "osprey/store/options.h"
#include "osprey/store/table_builder.h"
#include "osprey/store/version_edit.h"
#include "osprey/store/version_set.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

constexpr uint64_t kLevelSizeRatio = 10;

struct UserRange {
  std::string_view smallest;
  std::string_view largest;
};

UserRange RangeOf(const std::vector<FileMetaData>& files) {
  UserRange range{.smallest = ExtractUserKey(files.front().smallest),
                  .largest = ExtractUserKey(files.front().largest)};
  for (const FileMetaData& file : files) {
    range.smallest = std::min(range.smallest, ExtractUserKey(file.smallest));
    range.largest = std::max(range.largest, ExtractUserKey(file.largest));
  }
  return range;
}

// Level-0 files overlap one another, so every level-0 file touching the inputs' range must join,
// repeatedly, or an older version could move below a newer one that stayed behind.
std::vector<FileMetaData> ExpandLevel0(const Version& version, FileMetaData seed) {
  std::vector<FileMetaData> inputs = {std::move(seed)};
  while (true) {
    const UserRange range = RangeOf(inputs);
    std::vector<FileMetaData> expanded =
        OverlappingFiles(version, 0, range.smallest, range.largest);
    if (expanded.size() == inputs.size()) {
      return expanded;
    }
    inputs = std::move(expanded);
  }
}

// The first file after the level's compaction pointer, wrapping around, so successive
// compactions sweep the whole key space.
const FileMetaData& FileAfterPointer(const std::vector<FileMetaData>& files,
                                     std::string_view pointer) {
  if (!pointer.empty()) {
    for (const FileMetaData& file : files) {
      if (InternalKeyComparator{}(file.largest, pointer) > 0) {
        return file;
      }
    }
  }
  return files.front();
}

}  // namespace

uint64_t MaxBytesForLevel(int level, uint64_t level1_max_bytes) {
  uint64_t bytes = level1_max_bytes;
  for (int i = 1; i < level; ++i) {
    bytes *= kLevelSizeRatio;
  }
  return bytes;
}

std::vector<FileMetaData> OverlappingFiles(const Version& version, int level,
                                           std::string_view smallest_user_key,
                                           std::string_view largest_user_key) {
  std::vector<FileMetaData> overlapping;
  for (const FileMetaData& file : version.Files(level)) {
    if (ExtractUserKey(file.largest) >= smallest_user_key &&
        ExtractUserKey(file.smallest) <= largest_user_key) {
      overlapping.push_back(file);
    }
  }
  return overlapping;
}

bool IsBaseLevelForKey(const Version& version, int output_level, std::string_view user_key) {
  for (int level = output_level + 1; level < kNumLevels; ++level) {
    const std::vector<FileMetaData>& files = version.Files(level);
    auto file = std::ranges::partition_point(
        files, [user_key](const FileMetaData& f) { return ExtractUserKey(f.largest) < user_key; });
    if (file != files.end() && ExtractUserKey(file->smallest) <= user_key) {
      return false;
    }
  }
  return true;
}

std::optional<Compaction> PickCompaction(const VersionSet& versions, const DbOptions& options) {
  const Version& version = *versions.Current();
  int best_level = -1;
  double best_score = 0.0;
  // The last level has nowhere to compact to.
  for (int level = 0; level + 1 < kNumLevels; ++level) {
    const double score =
        level == 0 ? static_cast<double>(version.NumFiles(0)) / options.l0_compaction_trigger
                   : static_cast<double>(version.LevelBytes(level)) /
                         static_cast<double>(MaxBytesForLevel(level, options.level1_max_bytes));
    // Strictly greater, so level 0 wins a tie: its files slow every read.
    if (score > best_score) {
      best_score = score;
      best_level = level;
    }
  }
  if (best_score < 1.0) {
    return std::nullopt;
  }
  Compaction compaction;
  compaction.level = best_level;
  const FileMetaData& seed =
      FileAfterPointer(version.Files(best_level), versions.CompactPointer(best_level));
  compaction.inputs[0] =
      best_level == 0 ? ExpandLevel0(version, seed) : std::vector<FileMetaData>{seed};
  const UserRange range = RangeOf(compaction.inputs[0]);
  compaction.inputs[1] = OverlappingFiles(version, best_level + 1, range.smallest, range.largest);
  return compaction;
}

VersionFilter::Decision VersionFilter::Next(const ParsedInternalKey& key) {
  Decision decision;
  if (!has_current_user_key_ || key.user_key != current_user_key_) {
    current_user_key_.assign(key.user_key);
    has_current_user_key_ = true;
    previous_sequence_ = kMaxSequenceNumber;
    decision.new_user_key = true;
  }
  // A newer version already visible to every reader hides this one.
  const bool hidden = previous_sequence_ <= smallest_snapshot_;
  const bool obsolete_deletion = key.type == ValueType::kDeletion &&
                                 key.sequence <= smallest_snapshot_ &&
                                 IsBaseLevelForKey(*base_, output_level_, key.user_key);
  previous_sequence_ = key.sequence;
  decision.keep = !hidden && !obsolete_deletion;
  return decision;
}

absl::Status CompactionOutputs::OpenTable() {
  const uint64_t number = new_file_number_();
  numbers_.push_back(number);
  absl::StatusOr<std::unique_ptr<WritableFile>> file =
      env_->NewWritableFile(TableFileName(dir_, number));
  if (!file.ok()) {
    return file.status();
  }
  file_ = *std::move(file);
  builder_ = std::make_unique<TableBuilder>(options_->table, file_.get());
  current_ = FileMetaData{};
  current_.number = number;
  return absl::OkStatus();
}

absl::Status CompactionOutputs::CloseTable() {
  if (absl::Status status = builder_->Finish(); !status.ok()) {
    return status;
  }
  if (absl::Status status = file_->Sync(); !status.ok()) {
    return status;
  }
  if (absl::Status status = file_->Close(); !status.ok()) {
    return status;
  }
  current_.size = builder_->FileSize();
  files_.push_back(std::move(current_));
  builder_.reset();
  file_.reset();
  return absl::OkStatus();
}

absl::Status CompactionOutputs::Add(std::string_view internal_key, std::string_view value,
                                    bool new_user_key) {
  if (builder_ != nullptr && new_user_key && builder_->FileSize() >= options_->max_file_bytes) {
    if (absl::Status status = CloseTable(); !status.ok()) {
      return status;
    }
  }
  if (builder_ == nullptr) {
    if (absl::Status status = OpenTable(); !status.ok()) {
      return status;
    }
  }
  if (current_.smallest.empty()) {
    current_.smallest.assign(internal_key);
  }
  current_.largest.assign(internal_key);
  builder_->Add(internal_key, value);
  return absl::OkStatus();
}

absl::Status CompactionOutputs::Finish() {
  if (builder_ != nullptr) {
    if (absl::Status status = CloseTable(); !status.ok()) {
      return status;
    }
  }
  return env_->SyncDir(dir_);
}

}  // namespace osprey::store
