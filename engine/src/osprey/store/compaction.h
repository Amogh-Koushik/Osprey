#ifndef OSPREY_STORE_COMPACTION_H_
#define OSPREY_STORE_COMPACTION_H_

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/options.h"
#include "osprey/store/table_builder.h"
#include "osprey/store/version_edit.h"
#include "osprey/store/version_set.h"

namespace osprey::store {

// Files from `level` and the files of `level + 1` that overlap them; the output goes to
// `level + 1`.
struct Compaction {
  int level = 0;
  std::array<std::vector<FileMetaData>, 2> inputs;

  // One file with nothing below it to merge with: it can move down by a manifest edit alone.
  [[nodiscard]] bool IsTrivialMove() const { return inputs[0].size() == 1 && inputs[1].empty(); }
};

[[nodiscard]] uint64_t MaxBytesForLevel(int level, uint64_t level1_max_bytes);

// The most urgent compaction, or nullopt if every level is within its limit. Level 0 is scored
// by file count against the trigger, deeper levels by bytes against their target.
[[nodiscard]] std::optional<Compaction> PickCompaction(const VersionSet& versions,
                                                       const DbOptions& options);

// Files of `level` whose user-key range intersects [smallest, largest].
[[nodiscard]] std::vector<FileMetaData> OverlappingFiles(const Version& version, int level,
                                                         std::string_view smallest_user_key,
                                                         std::string_view largest_user_key);

// True if no level below `output_level` has a file covering `user_key`, so a deletion written
// to `output_level` hides nothing and can be dropped.
[[nodiscard]] bool IsBaseLevelForKey(const Version& version, int output_level,
                                     std::string_view user_key);

// Decides, entry by entry in internal-key order, which versions a compaction keeps: every version
// newer than the smallest snapshot, plus the newest at or below it; a deletion at or below it is
// dropped too when nothing older can lie below the output level.
class VersionFilter {
 public:
  VersionFilter(SequenceNumber smallest_snapshot, const Version* base, int output_level)
      : smallest_snapshot_(smallest_snapshot), base_(base), output_level_(output_level) {}

  struct Decision {
    bool new_user_key = false;
    bool keep = false;
  };
  [[nodiscard]] Decision Next(const ParsedInternalKey& key);

 private:
  SequenceNumber smallest_snapshot_;
  const Version* base_;
  int output_level_;
  std::string current_user_key_;
  bool has_current_user_key_ = false;
  // The previous entry's sequence for the current user key; kMaxSequenceNumber, above every
  // snapshot, before its first entry.
  SequenceNumber previous_sequence_ = kMaxSequenceNumber;
};

// The tables a compaction writes. A table is closed at the first new user key after it reaches
// `max_file_bytes`, so all versions of a key stay in one file.
class CompactionOutputs {
 public:
  CompactionOutputs(Env* env, std::string dir, const DbOptions* options,
                    std::function<uint64_t()> new_file_number)
      : env_(env),
        dir_(std::move(dir)),
        options_(options),
        new_file_number_(std::move(new_file_number)) {}

  [[nodiscard]] absl::Status Add(std::string_view internal_key, std::string_view value,
                                 bool new_user_key);
  // Closes the last table and syncs the directory, so the manifest may name the files.
  [[nodiscard]] absl::Status Finish();
  [[nodiscard]] std::vector<FileMetaData>& Files() { return files_; }
  // Every number taken, including those of tables that failed part way.
  [[nodiscard]] const std::vector<uint64_t>& Numbers() const { return numbers_; }

 private:
  [[nodiscard]] absl::Status OpenTable();
  [[nodiscard]] absl::Status CloseTable();

  Env* env_;
  std::string dir_;
  const DbOptions* options_;
  std::function<uint64_t()> new_file_number_;
  std::unique_ptr<WritableFile> file_;
  std::unique_ptr<TableBuilder> builder_;
  FileMetaData current_;
  std::vector<FileMetaData> files_;
  std::vector<uint64_t> numbers_;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_COMPACTION_H_
