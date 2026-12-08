#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "osprey/store/db.h"
#include "osprey/store/env.h"
#include "osprey/store/iterator.h"
#include "osprey/store/options.h"
#include "osprey/store/posix_env.h"
#include "osprey/store/version_edit.h"
#include "store.h"

namespace osprey::bench {
namespace {

using store::Db;
using store::DbOptions;
using store::Env;
using store::FileLock;
using store::InternalIterator;
using store::RandomAccessFile;
using store::ReadOptions;
using store::SequentialFile;
using store::WritableFile;
using store::WriteOptions;

// Forwards to another Env and counts the bytes appended to and read from files, so the
// benchmark can report amplification without counters inside the store.
class CountingEnv : public Env {
 public:
  explicit CountingEnv(Env* base) : base_(base) {}

  uint64_t BytesWritten() const { return written_.load(); }
  uint64_t BytesRead() const { return read_.load(); }

  absl::StatusOr<std::unique_ptr<SequentialFile>> NewSequentialFile(
      const std::string& path) override {
    absl::StatusOr<std::unique_ptr<SequentialFile>> file = base_->NewSequentialFile(path);
    if (!file.ok()) {
      return file.status();
    }
    return std::make_unique<CountedSequential>(*std::move(file), &read_);
  }
  absl::StatusOr<std::unique_ptr<RandomAccessFile>> NewRandomAccessFile(
      const std::string& path) override {
    absl::StatusOr<std::unique_ptr<RandomAccessFile>> file = base_->NewRandomAccessFile(path);
    if (!file.ok()) {
      return file.status();
    }
    return std::make_unique<CountedRandom>(*std::move(file), &read_);
  }
  absl::StatusOr<std::unique_ptr<WritableFile>> NewWritableFile(const std::string& path) override {
    return Count(base_->NewWritableFile(path));
  }
  absl::StatusOr<std::unique_ptr<WritableFile>> NewAppendableFile(
      const std::string& path) override {
    return Count(base_->NewAppendableFile(path));
  }
  bool FileExists(const std::string& path) override { return base_->FileExists(path); }
  absl::StatusOr<std::vector<std::string>> GetChildren(const std::string& dir) override {
    return base_->GetChildren(dir);
  }
  absl::StatusOr<uint64_t> GetFileSize(const std::string& path) override {
    return base_->GetFileSize(path);
  }
  absl::Status RemoveFile(const std::string& path) override { return base_->RemoveFile(path); }
  absl::Status RenameFile(const std::string& from, const std::string& to) override {
    return base_->RenameFile(from, to);
  }
  absl::Status LinkFile(const std::string& from, const std::string& to) override {
    return base_->LinkFile(from, to);
  }
  absl::Status TruncateFile(const std::string& path, uint64_t size) override {
    return base_->TruncateFile(path, size);
  }
  absl::Status CreateDir(const std::string& dir) override { return base_->CreateDir(dir); }
  absl::Status SyncDir(const std::string& dir) override { return base_->SyncDir(dir); }
  absl::StatusOr<std::unique_ptr<FileLock>> LockFile(const std::string& path) override {
    return base_->LockFile(path);
  }

 private:
  class CountedSequential : public SequentialFile {
   public:
    CountedSequential(std::unique_ptr<SequentialFile> base, std::atomic<uint64_t>* read)
        : base_(std::move(base)), read_(read) {}
    absl::StatusOr<std::string_view> Read(size_t n, char* scratch) override {
      absl::StatusOr<std::string_view> got = base_->Read(n, scratch);
      if (got.ok()) {
        read_->fetch_add(got->size());
      }
      return got;
    }

   private:
    std::unique_ptr<SequentialFile> base_;
    std::atomic<uint64_t>* read_;
  };

  class CountedRandom : public RandomAccessFile {
   public:
    CountedRandom(std::unique_ptr<RandomAccessFile> base, std::atomic<uint64_t>* read)
        : base_(std::move(base)), read_(read) {}
    absl::StatusOr<std::string_view> Read(uint64_t offset, size_t n, char* scratch) const override {
      absl::StatusOr<std::string_view> got = base_->Read(offset, n, scratch);
      if (got.ok()) {
        read_->fetch_add(got->size());
      }
      return got;
    }

   private:
    std::unique_ptr<RandomAccessFile> base_;
    std::atomic<uint64_t>* read_;
  };

  class CountedWritable : public WritableFile {
   public:
    CountedWritable(std::unique_ptr<WritableFile> base, std::atomic<uint64_t>* written)
        : base_(std::move(base)), written_(written) {}
    absl::Status Append(std::string_view data) override {
      written_->fetch_add(data.size());
      return base_->Append(data);
    }
    absl::Status Sync() override { return base_->Sync(); }
    absl::Status Close() override { return base_->Close(); }

   private:
    std::unique_ptr<WritableFile> base_;
    std::atomic<uint64_t>* written_;
  };

  absl::StatusOr<std::unique_ptr<WritableFile>> Count(
      absl::StatusOr<std::unique_ptr<WritableFile>> file) {
    if (!file.ok()) {
      return file.status();
    }
    return std::make_unique<CountedWritable>(*std::move(file), &written_);
  }

  Env* base_;
  std::atomic<uint64_t> written_{0};
  std::atomic<uint64_t> read_{0};
};

class OspreyCursor : public Cursor {
 public:
  explicit OspreyCursor(std::unique_ptr<InternalIterator> it) : it_(std::move(it)) {}
  void SeekToFirst() override { it_->SeekToFirst(); }
  void Seek(std::string_view target) override { it_->Seek(target); }
  void Next() override { it_->Next(); }
  [[nodiscard]] bool Valid() const override { return it_->Valid(); }
  [[nodiscard]] size_t EntryBytes() const override {
    return it_->Key().size() + it_->Value().size();
  }

 private:
  std::unique_ptr<InternalIterator> it_;
};

class OspreyStore : public Store {
 public:
  OspreyStore(const std::string& dir, size_t cache_bytes, bool compress) : env_(&posix_) {
    DbOptions options;
    options.env = &env_;
    options.create_if_missing = true;
    options.block_cache_bytes = cache_bytes;
    if (!compress) {
      options.table.compression = store::CompressionType::kNone;
    }
    absl::StatusOr<std::unique_ptr<Db>> db = Db::Open(options, dir);
    CHECK_OK(db.status());
    db_ = *std::move(db);
  }

  void Put(std::string_view key, std::string_view value, bool sync) override {
    CHECK_OK(db_->Put(WriteOptions{.sync = sync}, key, value));
  }
  size_t Get(std::string_view key) override {
    absl::StatusOr<std::string> value = db_->Get(ReadOptions{}, key);
    if (absl::IsNotFound(value.status())) {
      return 0;
    }
    CHECK_OK(value.status());
    return key.size() + value->size();
  }
  std::unique_ptr<Cursor> NewCursor(bool fill_cache) override {
    return std::make_unique<OspreyCursor>(db_->NewIterator(ReadOptions{.fill_cache = fill_cache}));
  }
  void Settle() override { CHECK_OK(db_->WaitForIdle()); }
  uint64_t BytesWritten() const override { return env_.BytesWritten(); }
  uint64_t BytesRead() const override { return env_.BytesRead(); }
  std::string Levels() override {
    std::string out;
    for (int level = 0; level < store::kNumLevels; ++level) {
      absl::StrAppendFormat(&out, " L%d %d files %.1f MB;", level, db_->NumFilesAtLevel(level),
                            static_cast<double>(db_->BytesAtLevel(level)) / 1048576.0);
    }
    return out;
  }
  int64_t StallMicros() override { return db_->StallMicros(); }

 private:
  store::PosixEnv posix_;
  CountingEnv env_;
  std::unique_ptr<Db> db_;
};

}  // namespace

std::unique_ptr<Store> OpenOsprey(const std::string& dir, size_t cache_bytes, bool compress) {
  return std::make_unique<OspreyStore>(dir, cache_bytes, compress);
}

}  // namespace osprey::bench
