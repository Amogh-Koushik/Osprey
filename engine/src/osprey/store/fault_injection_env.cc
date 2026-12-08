#include "osprey/store/fault_injection_env.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "osprey/store/env.h"

namespace osprey::store {
namespace {

std::string ParentOf(const std::string& path) {
  const size_t slash = path.rfind('/');
  return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

class FaultWritableFile : public WritableFile {
 public:
  FaultWritableFile(FaultInjectionEnv* env, std::string path, uint64_t generation,
                    std::unique_ptr<WritableFile> base)
      : env_(env), path_(std::move(path)), generation_(generation), base_(std::move(base)) {}

  absl::Status Append(std::string_view data) override {
    if (!env_->IsCurrent(generation_)) {
      return CrashedError();
    }
    return base_->Append(data);
  }

  absl::Status Sync() override {
    if (!env_->IsCurrent(generation_)) {
      return CrashedError();
    }
    if (absl::Status status = base_->Sync(); !status.ok()) {
      return status;
    }
    env_->RecordSync(path_);
    return absl::OkStatus();
  }

  absl::Status Close() override {
    if (!env_->IsCurrent(generation_)) {
      return CrashedError();
    }
    return base_->Close();
  }

 private:
  [[nodiscard]] absl::Status CrashedError() const {
    return absl::FailedPreconditionError(path_ + ": file was open when the Env crashed");
  }

  FaultInjectionEnv* env_;
  std::string path_;
  uint64_t generation_;
  std::unique_ptr<WritableFile> base_;
};

}  // namespace

bool FaultInjectionEnv::IsCurrent(uint64_t generation) {
  const absl::MutexLock lock(mutex_);
  return generation == generation_;
}

void FaultInjectionEnv::RecordSync(const std::string& path) {
  absl::StatusOr<uint64_t> size = base_->GetFileSize(path);
  const absl::MutexLock lock(mutex_);
  if (size.ok()) {
    synced_sizes_[path] = *size;
  }
}

absl::StatusOr<std::unique_ptr<WritableFile>> FaultInjectionEnv::Wrap(
    const std::string& path, absl::StatusOr<std::unique_ptr<WritableFile>> file) {
  if (!file.ok()) {
    return file.status();
  }
  const absl::MutexLock lock(mutex_);
  return std::make_unique<FaultWritableFile>(this, path, generation_, *std::move(file));
}

absl::StatusOr<std::unique_ptr<SequentialFile>> FaultInjectionEnv::NewSequentialFile(
    const std::string& path) {
  return base_->NewSequentialFile(path);
}

absl::StatusOr<std::unique_ptr<RandomAccessFile>> FaultInjectionEnv::NewRandomAccessFile(
    const std::string& path) {
  return base_->NewRandomAccessFile(path);
}

absl::StatusOr<std::unique_ptr<WritableFile>> FaultInjectionEnv::NewWritableFile(
    const std::string& path) {
  if (absl::Status status = RefuseIfCrashed(); !status.ok()) {
    return status;
  }
  const bool existed = base_->FileExists(path);
  {
    const absl::MutexLock lock(mutex_);
    if (!existed) {
      unsynced_creations_.insert(path);
    }
    // Truncation discards the old contents, so nothing of this file is durable until a Sync.
    synced_sizes_[path] = 0;
  }
  return Wrap(path, base_->NewWritableFile(path));
}

absl::StatusOr<std::unique_ptr<WritableFile>> FaultInjectionEnv::NewAppendableFile(
    const std::string& path) {
  if (absl::Status status = RefuseIfCrashed(); !status.ok()) {
    return status;
  }
  const bool existed = base_->FileExists(path);
  const uint64_t size = existed ? base_->GetFileSize(path).value_or(0) : 0;
  {
    const absl::MutexLock lock(mutex_);
    if (!existed) {
      unsynced_creations_.insert(path);
    }
    synced_sizes_.try_emplace(path, size);
  }
  return Wrap(path, base_->NewAppendableFile(path));
}

bool FaultInjectionEnv::FileExists(const std::string& path) { return base_->FileExists(path); }

absl::StatusOr<std::vector<std::string>> FaultInjectionEnv::GetChildren(const std::string& dir) {
  return base_->GetChildren(dir);
}

absl::StatusOr<uint64_t> FaultInjectionEnv::GetFileSize(const std::string& path) {
  return base_->GetFileSize(path);
}

std::optional<std::string> FaultInjectionEnv::ReadContents(const std::string& path) {
  absl::StatusOr<uint64_t> size = base_->GetFileSize(path);
  if (!size.ok()) {
    return std::nullopt;
  }
  absl::StatusOr<std::unique_ptr<RandomAccessFile>> file = base_->NewRandomAccessFile(path);
  CHECK_OK(file.status());
  std::string contents(*size, '\0');
  absl::StatusOr<std::string_view> read = (*file)->Read(0, *size, contents.data());
  CHECK_OK(read.status());
  contents.resize(read->size());
  return contents;
}

void FaultInjectionEnv::Restore(const std::string& path, const std::string& contents) {
  absl::StatusOr<std::unique_ptr<WritableFile>> file = base_->NewWritableFile(path);
  CHECK_OK(file.status());
  CHECK_OK((*file)->Append(contents));
  CHECK_OK((*file)->Close());
}

absl::Status FaultInjectionEnv::RemoveFile(const std::string& path) {
  if (absl::Status status = RefuseIfCrashed(); !status.ok()) {
    return status;
  }
  std::optional<std::string> contents = ReadContents(path);
  absl::Status status = base_->RemoveFile(path);
  if (!status.ok()) {
    return status;
  }
  const absl::MutexLock lock(mutex_);
  std::optional<uint64_t> synced;
  if (auto it = synced_sizes_.find(path); it != synced_sizes_.end()) {
    synced = it->second;
    synced_sizes_.erase(it);
  }
  // Removing a file whose creation never became durable leaves nothing to restore.
  if (unsynced_creations_.erase(path) == 0) {
    pending_changes_.push_back({.kind = PendingChange::Kind::kRemove,
                                .from = path,
                                .to = {},
                                .old_contents = std::move(contents),
                                .old_synced_size = synced});
  }
  return absl::OkStatus();
}

absl::Status FaultInjectionEnv::RenameFile(const std::string& from, const std::string& to) {
  if (absl::Status status = RefuseIfCrashed(); !status.ok()) {
    return status;
  }
  std::optional<std::string> replaced = ReadContents(to);
  absl::Status status = base_->RenameFile(from, to);
  if (!status.ok()) {
    return status;
  }
  const absl::MutexLock lock(mutex_);
  std::optional<uint64_t> replaced_synced;
  if (auto it = synced_sizes_.find(to); it != synced_sizes_.end()) {
    replaced_synced = it->second;
    synced_sizes_.erase(it);
  }
  if (auto it = synced_sizes_.find(from); it != synced_sizes_.end()) {
    const uint64_t moved = it->second;
    synced_sizes_.erase(it);
    synced_sizes_[to] = moved;
  }
  pending_changes_.push_back({.kind = PendingChange::Kind::kRename,
                              .from = from,
                              .to = to,
                              .old_contents = std::move(replaced),
                              .old_synced_size = replaced_synced});
  return absl::OkStatus();
}

absl::Status FaultInjectionEnv::LinkFile(const std::string& from, const std::string& to) {
  if (absl::Status status = RefuseIfCrashed(); !status.ok()) {
    return status;
  }
  absl::Status status = base_->LinkFile(from, to);
  if (!status.ok()) {
    return status;
  }
  const absl::MutexLock lock(mutex_);
  unsynced_creations_.insert(to);
  return absl::OkStatus();
}

absl::Status FaultInjectionEnv::TruncateFile(const std::string& path, uint64_t size) {
  if (absl::Status status = RefuseIfCrashed(); !status.ok()) {
    return status;
  }
  absl::Status status = base_->TruncateFile(path, size);
  if (!status.ok()) {
    return status;
  }
  const absl::MutexLock lock(mutex_);
  if (auto it = synced_sizes_.find(path); it != synced_sizes_.end()) {
    it->second = std::min(it->second, size);
  }
  return absl::OkStatus();
}

absl::Status FaultInjectionEnv::CreateDir(const std::string& dir) {
  if (absl::Status status = RefuseIfCrashed(); !status.ok()) {
    return status;
  }
  return base_->CreateDir(dir);
}

absl::Status FaultInjectionEnv::SyncDir(const std::string& dir) {
  if (absl::Status status = RefuseIfCrashed(); !status.ok()) {
    return status;
  }
  absl::Status status = base_->SyncDir(dir);
  if (!status.ok()) {
    return status;
  }
  const absl::MutexLock lock(mutex_);
  absl::erase_if(unsynced_creations_,
                 [&](const std::string& path) { return ParentOf(path) == dir; });
  std::erase_if(pending_changes_, [&](const PendingChange& change) {
    return ParentOf(change.from) == dir && (change.to.empty() || ParentOf(change.to) == dir);
  });
  return absl::OkStatus();
}

absl::StatusOr<std::unique_ptr<FileLock>> FaultInjectionEnv::LockFile(const std::string& path) {
  return base_->LockFile(path);
}

absl::Status FaultInjectionEnv::RefuseIfCrashed() {
  const absl::MutexLock lock(mutex_);
  if (crashed_) {
    return absl::UnavailableError("simulated crash: no disk changes until Reboot");
  }
  return absl::OkStatus();
}

void FaultInjectionEnv::Reboot() {
  const absl::MutexLock lock(mutex_);
  crashed_ = false;
}

void FaultInjectionEnv::SimulateCrash() {
  const absl::MutexLock lock(mutex_);
  ++generation_;
  crashed_ = true;
  for (const auto& [path, synced] : synced_sizes_) {
    if (base_->FileExists(path)) {
      CHECK_OK(base_->TruncateFile(path, synced));
    }
  }
  // Undo namespace changes newest first, so each one sees the state it was applied to.
  for (auto change = pending_changes_.rbegin(); change != pending_changes_.rend(); ++change) {
    if (change->kind == PendingChange::Kind::kRename) {
      CHECK_OK(base_->RenameFile(change->to, change->from));
      if (change->old_contents.has_value()) {
        Restore(change->to, change->old_contents->substr(
                                0, change->old_synced_size.value_or(change->old_contents->size())));
      }
    } else if (change->old_contents.has_value()) {
      Restore(change->from, change->old_contents->substr(
                                0, change->old_synced_size.value_or(change->old_contents->size())));
    }
  }
  for (const std::string& path : unsynced_creations_) {
    if (base_->FileExists(path)) {
      CHECK_OK(base_->RemoveFile(path));
    }
  }
  synced_sizes_.clear();
  unsynced_creations_.clear();
  pending_changes_.clear();
}

}  // namespace osprey::store
