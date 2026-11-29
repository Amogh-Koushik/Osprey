#ifndef OSPREY_STORE_MEM_ENV_H_
#define OSPREY_STORE_MEM_ENV_H_

#include <cstdint>
#include <memory>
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

// An Env that keeps every file in memory, for fast deterministic tests. Paths are plain strings;
// a file belongs to the directory named by everything before its last '/'. Thread-safe. Data
// written through a file stays readable after the file object is destroyed, as on disk.
class MemEnv : public Env {
 public:
  // The contents of one file; shared by every open handle and by hard links.
  struct FileData {
    absl::Mutex mutex;
    std::string bytes ABSL_GUARDED_BY(mutex);
  };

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

 private:
  absl::StatusOr<std::shared_ptr<FileData>> Find(const std::string& path)
      ABSL_LOCKS_EXCLUDED(mutex_);
  void Unlock(const std::string& path) ABSL_LOCKS_EXCLUDED(mutex_);

  absl::Mutex mutex_;
  absl::flat_hash_map<std::string, std::shared_ptr<FileData>> files_ ABSL_GUARDED_BY(mutex_);
  absl::flat_hash_set<std::string> dirs_ ABSL_GUARDED_BY(mutex_);
  absl::flat_hash_set<std::string> locks_ ABSL_GUARDED_BY(mutex_);
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_MEM_ENV_H_
