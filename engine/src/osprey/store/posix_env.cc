#include "osprey/store/posix_env.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "osprey/store/env.h"

namespace osprey::store {
namespace {

// Large enough that a burst of small log records costs one write(2), small enough to keep the
// unsynced window short.
constexpr size_t kWriteBufferBytes = size_t{64} * 1024;

absl::Status PosixError(std::string_view context, int error_number) {
  return absl::ErrnoToStatus(error_number, context);
}

// Closes a descriptor when it goes out of scope.
class ScopedFd {
 public:
  explicit ScopedFd(int fd) : fd_(fd) {}
  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;
  ScopedFd(ScopedFd&&) = delete;
  ScopedFd& operator=(ScopedFd&&) = delete;
  ~ScopedFd() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  [[nodiscard]] int Get() const { return fd_; }

 private:
  int fd_;
};

absl::StatusOr<int> OpenFile(const std::string& path, int flags) {
  while (true) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open(2) is variadic in POSIX itself.
    const int fd = ::open(path.c_str(), flags | O_CLOEXEC, 0644);
    if (fd >= 0) {
      return fd;
    }
    if (errno != EINTR) {
      return PosixError(path, errno);
    }
  }
}

class PosixSequentialFile : public SequentialFile {
 public:
  PosixSequentialFile(std::string path, int fd) : path_(std::move(path)), fd_(fd) {}

  absl::StatusOr<std::string_view> Read(size_t n, char* scratch) override {
    while (true) {
      const ssize_t count = ::read(fd_.Get(), scratch, n);
      if (count >= 0) {
        return std::string_view(scratch, static_cast<size_t>(count));
      }
      if (errno != EINTR) {
        return PosixError(path_, errno);
      }
    }
  }

 private:
  std::string path_;
  ScopedFd fd_;
};

class PosixRandomAccessFile : public RandomAccessFile {
 public:
  PosixRandomAccessFile(std::string path, int fd) : path_(std::move(path)), fd_(fd) {}

  absl::StatusOr<std::string_view> Read(uint64_t offset, size_t n, char* scratch) const override {
    size_t total = 0;
    // pread may return fewer bytes than asked before the end of the file, so keep reading.
    while (total < n) {
      const ssize_t count =
          ::pread(fd_.Get(), scratch + total, n - total, static_cast<off_t>(offset + total));
      if (count < 0) {
        if (errno == EINTR) {
          continue;
        }
        return PosixError(path_, errno);
      }
      if (count == 0) {
        break;
      }
      total += static_cast<size_t>(count);
    }
    return std::string_view(scratch, total);
  }

 private:
  std::string path_;
  ScopedFd fd_;
};

class PosixWritableFile : public WritableFile {
 public:
  PosixWritableFile(std::string path, int fd) : path_(std::move(path)), fd_(fd) {
    buffer_.reserve(kWriteBufferBytes);
  }
  PosixWritableFile(const PosixWritableFile&) = delete;
  PosixWritableFile& operator=(const PosixWritableFile&) = delete;
  PosixWritableFile(PosixWritableFile&&) = delete;
  PosixWritableFile& operator=(PosixWritableFile&&) = delete;
  ~PosixWritableFile() override {
    if (fd_ >= 0) {
      // A destructor cannot report errors; callers that need the data call Close or Sync.
      FlushBuffer().IgnoreError();
      ::close(fd_);
    }
  }

  absl::Status Append(std::string_view data) override {
    if (buffer_.size() + data.size() <= kWriteBufferBytes) {
      buffer_.append(data);
      return absl::OkStatus();
    }
    if (absl::Status status = FlushBuffer(); !status.ok()) {
      return status;
    }
    if (data.size() <= kWriteBufferBytes) {
      buffer_.append(data);
      return absl::OkStatus();
    }
    return WriteAll(data);
  }

  absl::Status Sync() override {
    if (absl::Status status = FlushBuffer(); !status.ok()) {
      return status;
    }
    if (::fdatasync(fd_) != 0) {
      return PosixError(path_, errno);
    }
    return absl::OkStatus();
  }

  absl::Status Close() override {
    absl::Status status = FlushBuffer();
    if (::close(fd_) != 0 && status.ok()) {
      status = PosixError(path_, errno);
    }
    fd_ = -1;
    return status;
  }

 private:
  absl::Status FlushBuffer() {
    absl::Status status = WriteAll(buffer_);
    buffer_.clear();
    return status;
  }

  absl::Status WriteAll(std::string_view data) {
    while (!data.empty()) {
      const ssize_t count = ::write(fd_, data.data(), data.size());
      if (count < 0) {
        if (errno == EINTR) {
          continue;
        }
        return PosixError(path_, errno);
      }
      data.remove_prefix(static_cast<size_t>(count));
    }
    return absl::OkStatus();
  }

  std::string path_;
  int fd_;
  std::string buffer_;
};

class PosixFileLock : public FileLock {
 public:
  explicit PosixFileLock(int fd) : fd_(fd) {}

 private:
  // Closing the descriptor releases the flock.
  ScopedFd fd_;
};

}  // namespace

absl::StatusOr<std::unique_ptr<SequentialFile>> PosixEnv::NewSequentialFile(
    const std::string& path) {
  absl::StatusOr<int> fd = OpenFile(path, O_RDONLY);
  if (!fd.ok()) {
    return fd.status();
  }
  return std::make_unique<PosixSequentialFile>(path, *fd);
}

absl::StatusOr<std::unique_ptr<RandomAccessFile>> PosixEnv::NewRandomAccessFile(
    const std::string& path) {
  absl::StatusOr<int> fd = OpenFile(path, O_RDONLY);
  if (!fd.ok()) {
    return fd.status();
  }
  return std::make_unique<PosixRandomAccessFile>(path, *fd);
}

absl::StatusOr<std::unique_ptr<WritableFile>> PosixEnv::NewWritableFile(const std::string& path) {
  absl::StatusOr<int> fd = OpenFile(path, O_WRONLY | O_CREAT | O_TRUNC);
  if (!fd.ok()) {
    return fd.status();
  }
  return std::make_unique<PosixWritableFile>(path, *fd);
}

absl::StatusOr<std::unique_ptr<WritableFile>> PosixEnv::NewAppendableFile(const std::string& path) {
  absl::StatusOr<int> fd = OpenFile(path, O_WRONLY | O_CREAT | O_APPEND);
  if (!fd.ok()) {
    return fd.status();
  }
  return std::make_unique<PosixWritableFile>(path, *fd);
}

bool PosixEnv::FileExists(const std::string& path) { return ::access(path.c_str(), F_OK) == 0; }

absl::StatusOr<std::vector<std::string>> PosixEnv::GetChildren(const std::string& dir) {
  // The error_code overloads report failures without exceptions, which this codebase disables.
  std::error_code error;
  std::filesystem::directory_iterator entries(dir, error);
  if (error) {
    return PosixError(dir, error.value());
  }
  std::vector<std::string> children;
  for (const std::filesystem::directory_iterator end; entries != end; entries.increment(error)) {
    if (error) {
      return PosixError(dir, error.value());
    }
    children.push_back(entries->path().filename().string());
  }
  if (error) {
    return PosixError(dir, error.value());
  }
  return children;
}

absl::StatusOr<uint64_t> PosixEnv::GetFileSize(const std::string& path) {
  struct stat info{};
  if (::stat(path.c_str(), &info) != 0) {
    return PosixError(path, errno);
  }
  return static_cast<uint64_t>(info.st_size);
}

absl::Status PosixEnv::RemoveFile(const std::string& path) {
  if (::unlink(path.c_str()) != 0) {
    return PosixError(path, errno);
  }
  return absl::OkStatus();
}

absl::Status PosixEnv::RenameFile(const std::string& from, const std::string& to) {
  if (::rename(from.c_str(), to.c_str()) != 0) {
    return PosixError(absl::StrCat(from, " -> ", to), errno);
  }
  return absl::OkStatus();
}

absl::Status PosixEnv::LinkFile(const std::string& from, const std::string& to) {
  if (::link(from.c_str(), to.c_str()) != 0) {
    return PosixError(absl::StrCat(from, " -> ", to), errno);
  }
  return absl::OkStatus();
}

absl::Status PosixEnv::TruncateFile(const std::string& path, uint64_t size) {
  if (::truncate(path.c_str(), static_cast<off_t>(size)) != 0) {
    return PosixError(path, errno);
  }
  return absl::OkStatus();
}

absl::Status PosixEnv::CreateDir(const std::string& dir) {
  if (::mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) {
    return PosixError(dir, errno);
  }
  return absl::OkStatus();
}

absl::Status PosixEnv::SyncDir(const std::string& dir) {
  absl::StatusOr<int> fd = OpenFile(dir, O_RDONLY | O_DIRECTORY);
  if (!fd.ok()) {
    return fd.status();
  }
  const ScopedFd owned(*fd);
  if (::fsync(owned.Get()) != 0) {
    return PosixError(dir, errno);
  }
  return absl::OkStatus();
}

absl::StatusOr<std::unique_ptr<FileLock>> PosixEnv::LockFile(const std::string& path) {
  absl::StatusOr<int> fd = OpenFile(path, O_RDWR | O_CREAT);
  if (!fd.ok()) {
    return fd.status();
  }
  auto lock = std::make_unique<PosixFileLock>(*fd);
  // flock locks belong to the open file description, so a second open of the same path fails
  // here even within this process, which is what keeps one database open once.
  if (::flock(*fd, LOCK_EX | LOCK_NB) != 0) {
    const int error_number = errno;
    if (error_number == EWOULDBLOCK) {
      return absl::UnavailableError(absl::StrCat(path, ": locked by another holder"));
    }
    return PosixError(path, error_number);
  }
  return lock;
}

}  // namespace osprey::store
