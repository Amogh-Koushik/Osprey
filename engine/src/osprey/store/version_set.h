#ifndef OSPREY_STORE_VERSION_SET_H_
#define OSPREY_STORE_VERSION_SET_H_

#include <array>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/log_writer.h"
#include "osprey/store/version_edit.h"

namespace osprey::store {

// The table files that make up the database at one moment. Level 0 is ordered by file number
// (newer files have larger numbers and may overlap); every deeper level is ordered by key and its
// files do not overlap. Immutable once published, so it can be shared with readers freely.
class Version {
 public:
  [[nodiscard]] const std::vector<FileMetaData>& Files(int level) const { return files_[level]; }
  [[nodiscard]] int NumFiles(int level) const { return static_cast<int>(files_[level].size()); }
  [[nodiscard]] uint64_t LevelBytes(int level) const;

 private:
  friend class VersionSet;

  std::array<std::vector<FileMetaData>, kNumLevels> files_;
};

// The current version, the manifest that records how it was reached, and the database counters
// (next file number, last sequence, live log). Versions are shared pointers: a reader keeps the
// version it started with alive, and a file stays live while any surviving version names it.
// Not thread-safe; the database serializes every call under its mutex.
class VersionSet {
 public:
  VersionSet(std::string dir, Env* env) : dir_(std::move(dir)), env_(env) {}

  // Reads CURRENT and replays its manifest; creates an empty database if CURRENT is missing and
  // `create_if_missing` is set, otherwise returns NotFound.
  [[nodiscard]] absl::Status Recover(bool create_if_missing);
  // Durably records the edit, then makes the resulting version current. The first call after
  // Recover starts a new manifest with a snapshot of the whole state, so manifests stay short.
  [[nodiscard]] absl::Status LogAndApply(const VersionEdit& edit);

  [[nodiscard]] std::shared_ptr<const Version> Current() const { return current_; }
  [[nodiscard]] uint64_t NewFileNumber() { return next_file_number_++; }
  void MarkFileNumberUsed(uint64_t number);
  [[nodiscard]] SequenceNumber LastSequence() const { return last_sequence_; }
  void SetLastSequence(SequenceNumber sequence) { last_sequence_ = sequence; }
  [[nodiscard]] uint64_t LogNumber() const { return log_number_; }
  [[nodiscard]] uint64_t ManifestNumber() const { return manifest_number_; }
  [[nodiscard]] const std::string& CompactPointer(int level) const {
    return compact_pointers_[level];
  }
  // One edit that rebuilds the current state from nothing: every file and every counter. A new
  // manifest starts with it, and so does a checkpoint's.
  [[nodiscard]] VersionEdit SnapshotEdit() const;
  // Table files named by any version still in use, including the current one.
  [[nodiscard]] std::set<uint64_t> LiveFiles();

 private:
  [[nodiscard]] static absl::StatusOr<std::shared_ptr<Version>> Apply(const Version& base,
                                                                      const VersionEdit& edit);
  [[nodiscard]] absl::Status StartManifest();
  void Install(std::shared_ptr<const Version> version);

  std::string dir_;
  Env* env_;
  std::shared_ptr<const Version> current_ = std::make_shared<Version>();
  std::vector<std::weak_ptr<const Version>> versions_;
  std::unique_ptr<LogWriter> manifest_;
  uint64_t manifest_number_ = 0;
  uint64_t next_file_number_ = 2;
  SequenceNumber last_sequence_ = 0;
  uint64_t log_number_ = 0;
  std::array<std::string, kNumLevels> compact_pointers_;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_VERSION_SET_H_
