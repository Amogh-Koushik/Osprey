#ifndef OSPREY_STORE_FAULT_INJECTION_ENV_H_
#define OSPREY_STORE_FAULT_INJECTION_ENV_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "osprey/store/env.h"

namespace osprey::store {

// Wraps another Env and remembers what a power loss could still destroy: bytes appended since a
// file's last Sync, and creations, renames and removals not yet followed by SyncDir on their
// directory. SimulateCrash() destroys exactly that, so crash tests can check that the store
// survives by relying only on what it made durable.
//
// Assumes files are not renamed while open for writing, which holds for the store's logs and
// tables. Files that existed before they were first touched through this Env count as durable.
// Keeps the old contents of removed and replaced files in memory, so it is meant for tests.
// Does not own `base`. Thread-safe.
class FaultInjectionEnv : public Env {
 public:
  explicit FaultInjectionEnv(Env* base) : base_(base) {}

  absl::StatusOr<std::unique_ptr<SequentialFile>> NewSequentialFile(
      const std::string& path) override;
  absl::StatusOr<std::unique_ptr<RandomAccessFile>> NewRandomAccessFile(
      const std::string& path) override;
  absl::StatusOr<std::unique_ptr<WritableFile>> NewWritableFile(const std::string& path) override;
  absl::StatusOr<std::unique_ptr<WritableFile>> NewAppendableFile(const std::string& path) override;
  bool FileExists(const std::string& path) override;
  absl::StatusOr<std::vector<std::string>> GetChildren(const std::string& dir) override;
  absl::StatusOr<uint64_t> GetFileSize(const std::string& path) override;
  absl::Status RemoveFile(const std::string& path) override;
  absl::Status RenameFile(const std::string& from, const std::string& to) override;
  absl::Status LinkFile(const std::string& from, const std::string& to) override;
  absl::Status TruncateFile(const std::string& path, uint64_t size) override;
  absl::Status CreateDir(const std::string& dir) override;
  absl::Status SyncDir(const std::string& dir) override;
  absl::StatusOr<std::unique_ptr<FileLock>> LockFile(const std::string& path) override;

  // Discards everything not yet durable. Writable files opened before the crash reject further
  // calls, like file descriptors of a process that died, and until Reboot every call that would
  // change the disk fails with Unavailable, so threads of the dead process cannot touch it.
  void SimulateCrash() ABSL_LOCKS_EXCLUDED(mutex_);
  void Reboot() ABSL_LOCKS_EXCLUDED(mutex_);

  // Called by the writable files this Env hands out.
  [[nodiscard]] bool IsCurrent(uint64_t generation) ABSL_LOCKS_EXCLUDED(mutex_);
  void RecordSync(const std::string& path) ABSL_LOCKS_EXCLUDED(mutex_);

 private:
  [[nodiscard]] absl::Status RefuseIfCrashed() ABSL_LOCKS_EXCLUDED(mutex_);

 public:
 private:
  // A namespace change not yet made durable, with what is needed to reverse it.
  struct PendingChange {
    enum class Kind : uint8_t { kRename, kRemove };
    Kind kind;
    std::string from;
    std::string to;
    // For a rename, the replaced destination; for a removal, the removed file.
    std::optional<std::string> old_contents;
    std::optional<uint64_t> old_synced_size;
  };

  absl::StatusOr<std::unique_ptr<WritableFile>> Wrap(
      const std::string& path, absl::StatusOr<std::unique_ptr<WritableFile>> file)
      ABSL_LOCKS_EXCLUDED(mutex_);
  std::optional<std::string> ReadContents(const std::string& path);
  void Restore(const std::string& path, const std::string& contents);

  Env* base_;
  absl::Mutex mutex_;
  uint64_t generation_ ABSL_GUARDED_BY(mutex_) = 0;
  bool crashed_ ABSL_GUARDED_BY(mutex_) = false;
  // Durable length of every file written through this Env.
  absl::flat_hash_map<std::string, uint64_t> synced_sizes_ ABSL_GUARDED_BY(mutex_);
  absl::flat_hash_set<std::string> unsynced_creations_ ABSL_GUARDED_BY(mutex_);
  std::vector<PendingChange> pending_changes_ ABSL_GUARDED_BY(mutex_);
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_FAULT_INJECTION_ENV_H_
