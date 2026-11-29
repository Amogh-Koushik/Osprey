#ifndef OSPREY_STORE_ENV_H_
#define OSPREY_STORE_ENV_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace osprey::store {

// A file read from start to end, such as a write-ahead log during recovery. One thread at a time.
class SequentialFile {
 public:
  SequentialFile() = default;
  SequentialFile(const SequentialFile&) = delete;
  SequentialFile& operator=(const SequentialFile&) = delete;
  SequentialFile(SequentialFile&&) = delete;
  SequentialFile& operator=(SequentialFile&&) = delete;
  virtual ~SequentialFile() = default;

  // Reads up to `n` bytes into `scratch` and returns them; an empty result means end of file.
  virtual absl::StatusOr<std::string_view> Read(size_t n, char* scratch) = 0;
};

// A file read at arbitrary offsets, such as an SSTable. Read is const and safe to call from many
// threads at once.
class RandomAccessFile {
 public:
  RandomAccessFile() = default;
  RandomAccessFile(const RandomAccessFile&) = delete;
  RandomAccessFile& operator=(const RandomAccessFile&) = delete;
  RandomAccessFile(RandomAccessFile&&) = delete;
  RandomAccessFile& operator=(RandomAccessFile&&) = delete;
  virtual ~RandomAccessFile() = default;

  // Returns fewer than `n` bytes only when the file ends before `offset + n`.
  virtual absl::StatusOr<std::string_view> Read(uint64_t offset, size_t n, char* scratch) const = 0;
};

// A file written by appending. Appended bytes may be lost in a crash until Sync returns. One
// thread at a time.
class WritableFile {
 public:
  WritableFile() = default;
  WritableFile(const WritableFile&) = delete;
  WritableFile& operator=(const WritableFile&) = delete;
  WritableFile(WritableFile&&) = delete;
  WritableFile& operator=(WritableFile&&) = delete;
  virtual ~WritableFile() = default;

  virtual absl::Status Append(std::string_view data) = 0;
  // Makes every appended byte durable (fdatasync on POSIX).
  virtual absl::Status Sync() = 0;
  virtual absl::Status Close() = 0;
};

// Held while a database is open, so two processes cannot open it at once; released on destruction.
class FileLock {
 public:
  FileLock() = default;
  FileLock(const FileLock&) = delete;
  FileLock& operator=(const FileLock&) = delete;
  FileLock(FileLock&&) = delete;
  FileLock& operator=(FileLock&&) = delete;
  virtual ~FileLock() = default;
};

// Every filesystem operation the store performs. Creating, renaming and removing a file become
// durable only after SyncDir on its directory, as on Linux; FaultInjectionEnv relies on callers
// following that rule. Implementations are thread-safe.
class Env {
 public:
  Env() = default;
  Env(const Env&) = delete;
  Env& operator=(const Env&) = delete;
  Env(Env&&) = delete;
  Env& operator=(Env&&) = delete;
  virtual ~Env() = default;

  virtual absl::StatusOr<std::unique_ptr<SequentialFile>> NewSequentialFile(
      const std::string& path) = 0;
  virtual absl::StatusOr<std::unique_ptr<RandomAccessFile>> NewRandomAccessFile(
      const std::string& path) = 0;
  // Creates the file, or truncates it if it exists.
  virtual absl::StatusOr<std::unique_ptr<WritableFile>> NewWritableFile(
      const std::string& path) = 0;
  // Creates the file if it does not exist and appends after its current contents.
  virtual absl::StatusOr<std::unique_ptr<WritableFile>> NewAppendableFile(
      const std::string& path) = 0;

  virtual bool FileExists(const std::string& path) = 0;
  // Names (not paths) of the entries in `dir`.
  virtual absl::StatusOr<std::vector<std::string>> GetChildren(const std::string& dir) = 0;
  virtual absl::StatusOr<uint64_t> GetFileSize(const std::string& path) = 0;
  virtual absl::Status RemoveFile(const std::string& path) = 0;
  // Replaces `to` if it exists.
  virtual absl::Status RenameFile(const std::string& from, const std::string& to) = 0;
  // A second name for the same file; checkpoints use it to share SSTables without copying.
  virtual absl::Status LinkFile(const std::string& from, const std::string& to) = 0;
  virtual absl::Status TruncateFile(const std::string& path, uint64_t size) = 0;
  // Succeeds if the directory already exists.
  virtual absl::Status CreateDir(const std::string& dir) = 0;
  virtual absl::Status SyncDir(const std::string& dir) = 0;
  // Fails with Unavailable while another holder has the lock.
  virtual absl::StatusOr<std::unique_ptr<FileLock>> LockFile(const std::string& path) = 0;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_ENV_H_
