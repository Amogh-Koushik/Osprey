#include "osprey/store/mem_env.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "osprey/store/env.h"

namespace osprey::store {
namespace {

std::string ParentOf(const std::string& path) {
  const size_t slash = path.rfind('/');
  return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

class MemSequentialFile : public SequentialFile {
 public:
  explicit MemSequentialFile(std::shared_ptr<MemEnv::FileData> data) : data_(std::move(data)) {}

  absl::StatusOr<std::string_view> Read(size_t n, char* scratch) override {
    const absl::MutexLock lock(data_->mutex);
    const size_t available = data_->bytes.size() - std::min(offset_, data_->bytes.size());
    const size_t count = std::min(n, available);
    data_->bytes.copy(scratch, count, offset_);
    offset_ += count;
    return std::string_view(scratch, count);
  }

 private:
  std::shared_ptr<MemEnv::FileData> data_;
  size_t offset_ = 0;
};

class MemRandomAccessFile : public RandomAccessFile {
 public:
  explicit MemRandomAccessFile(std::shared_ptr<MemEnv::FileData> data) : data_(std::move(data)) {}

  absl::StatusOr<std::string_view> Read(uint64_t offset, size_t n, char* scratch) const override {
    const absl::MutexLock lock(data_->mutex);
    if (offset >= data_->bytes.size()) {
      return std::string_view();
    }
    const size_t count = std::min<size_t>(n, data_->bytes.size() - offset);
    data_->bytes.copy(scratch, count, offset);
    return std::string_view(scratch, count);
  }

 private:
  std::shared_ptr<MemEnv::FileData> data_;
};

class MemWritableFile : public WritableFile {
 public:
  explicit MemWritableFile(std::shared_ptr<MemEnv::FileData> data) : data_(std::move(data)) {}

  absl::Status Append(std::string_view bytes) override {
    const absl::MutexLock lock(data_->mutex);
    data_->bytes.append(bytes);
    return absl::OkStatus();
  }

  absl::Status Sync() override { return absl::OkStatus(); }
  absl::Status Close() override { return absl::OkStatus(); }

 private:
  std::shared_ptr<MemEnv::FileData> data_;
};

class CallbackLock : public FileLock {
 public:
  explicit CallbackLock(std::function<void()> release) : release_(std::move(release)) {}
  CallbackLock(const CallbackLock&) = delete;
  CallbackLock& operator=(const CallbackLock&) = delete;
  CallbackLock(CallbackLock&&) = delete;
  CallbackLock& operator=(CallbackLock&&) = delete;
  ~CallbackLock() override { release_(); }

 private:
  std::function<void()> release_;
};

absl::Status NotFound(const std::string& path) {
  return absl::NotFoundError(absl::StrCat(path, ": no such file"));
}

}  // namespace

absl::StatusOr<std::shared_ptr<MemEnv::FileData>> MemEnv::Find(const std::string& path) {
  const absl::MutexLock lock(mutex_);
  auto it = files_.find(path);
  if (it == files_.end()) {
    return NotFound(path);
  }
  return it->second;
}

absl::StatusOr<std::unique_ptr<SequentialFile>> MemEnv::NewSequentialFile(const std::string& path) {
  absl::StatusOr<std::shared_ptr<FileData>> data = Find(path);
  if (!data.ok()) {
    return data.status();
  }
  return std::make_unique<MemSequentialFile>(*std::move(data));
}

absl::StatusOr<std::unique_ptr<RandomAccessFile>> MemEnv::NewRandomAccessFile(
    const std::string& path) {
  absl::StatusOr<std::shared_ptr<FileData>> data = Find(path);
  if (!data.ok()) {
    return data.status();
  }
  return std::make_unique<MemRandomAccessFile>(*std::move(data));
}

absl::StatusOr<std::unique_ptr<WritableFile>> MemEnv::NewWritableFile(const std::string& path) {
  const absl::MutexLock lock(mutex_);
  if (!dirs_.contains(ParentOf(path))) {
    return absl::NotFoundError(absl::StrCat(ParentOf(path), ": no such directory"));
  }
  // A new FileData, not a cleared one: a hard link to the old name keeps the old contents.
  auto data = std::make_shared<FileData>();
  files_[path] = data;
  return std::make_unique<MemWritableFile>(std::move(data));
}

absl::StatusOr<std::unique_ptr<WritableFile>> MemEnv::NewAppendableFile(const std::string& path) {
  const absl::MutexLock lock(mutex_);
  if (!dirs_.contains(ParentOf(path))) {
    return absl::NotFoundError(absl::StrCat(ParentOf(path), ": no such directory"));
  }
  std::shared_ptr<FileData>& data = files_[path];
  if (data == nullptr) {
    data = std::make_shared<FileData>();
  }
  return std::make_unique<MemWritableFile>(data);
}

bool MemEnv::FileExists(const std::string& path) {
  const absl::MutexLock lock(mutex_);
  return files_.contains(path) || dirs_.contains(path);
}

absl::StatusOr<std::vector<std::string>> MemEnv::GetChildren(const std::string& dir) {
  const absl::MutexLock lock(mutex_);
  if (!dirs_.contains(dir)) {
    return absl::NotFoundError(absl::StrCat(dir, ": no such directory"));
  }
  std::vector<std::string> children;
  for (const auto& [path, data] : files_) {
    if (ParentOf(path) == dir) {
      children.push_back(path.substr(dir.size() + 1));
    }
  }
  for (const std::string& path : dirs_) {
    if (!path.empty() && ParentOf(path) == dir) {
      children.push_back(path.substr(dir.size() + 1));
    }
  }
  return children;
}

absl::StatusOr<uint64_t> MemEnv::GetFileSize(const std::string& path) {
  absl::StatusOr<std::shared_ptr<FileData>> data = Find(path);
  if (!data.ok()) {
    return data.status();
  }
  const absl::MutexLock lock((*data)->mutex);
  return (*data)->bytes.size();
}

absl::Status MemEnv::RemoveFile(const std::string& path) {
  const absl::MutexLock lock(mutex_);
  if (files_.erase(path) == 0) {
    return NotFound(path);
  }
  return absl::OkStatus();
}

absl::Status MemEnv::RenameFile(const std::string& from, const std::string& to) {
  const absl::MutexLock lock(mutex_);
  auto it = files_.find(from);
  if (it == files_.end()) {
    return NotFound(from);
  }
  std::shared_ptr<FileData> data = std::move(it->second);
  files_.erase(it);
  files_[to] = std::move(data);
  return absl::OkStatus();
}

absl::Status MemEnv::LinkFile(const std::string& from, const std::string& to) {
  const absl::MutexLock lock(mutex_);
  auto it = files_.find(from);
  if (it == files_.end()) {
    return NotFound(from);
  }
  if (files_.contains(to)) {
    return absl::AlreadyExistsError(absl::StrCat(to, ": file exists"));
  }
  // Copy before inserting: the insert may rehash and free the slot `it` points into.
  std::shared_ptr<FileData> data = it->second;
  files_[to] = std::move(data);
  return absl::OkStatus();
}

absl::Status MemEnv::TruncateFile(const std::string& path, uint64_t size) {
  absl::StatusOr<std::shared_ptr<FileData>> data = Find(path);
  if (!data.ok()) {
    return data.status();
  }
  const absl::MutexLock lock((*data)->mutex);
  (*data)->bytes.resize(size, '\0');
  return absl::OkStatus();
}

absl::Status MemEnv::CreateDir(const std::string& dir) {
  const absl::MutexLock lock(mutex_);
  dirs_.insert(dir);
  return absl::OkStatus();
}

absl::Status MemEnv::SyncDir(const std::string& dir) {
  const absl::MutexLock lock(mutex_);
  if (!dirs_.contains(dir)) {
    return absl::NotFoundError(absl::StrCat(dir, ": no such directory"));
  }
  return absl::OkStatus();
}

absl::StatusOr<std::unique_ptr<FileLock>> MemEnv::LockFile(const std::string& path) {
  const absl::MutexLock lock(mutex_);
  if (!locks_.insert(path).second) {
    return absl::UnavailableError(absl::StrCat(path, ": already locked"));
  }
  return std::make_unique<CallbackLock>([this, path] { Unlock(path); });
}

void MemEnv::Unlock(const std::string& path) {
  const absl::MutexLock lock(mutex_);
  locks_.erase(path);
}

}  // namespace osprey::store
