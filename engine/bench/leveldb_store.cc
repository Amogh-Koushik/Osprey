#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "absl/log/check.h"
#include "absl/strings/str_format.h"
#include "leveldb/cache.h"
#include "leveldb/db.h"
#include "leveldb/env.h"
#include "leveldb/filter_policy.h"
#include "leveldb/iterator.h"
#include "leveldb/options.h"
#include "leveldb/slice.h"
#include "leveldb/status.h"
#include "store.h"

namespace osprey::bench {
namespace {

leveldb::Slice ToSlice(std::string_view s) { return {s.data(), s.size()}; }

// LevelDB's counterpart of the Osprey benchmark's CountingEnv: counts bytes appended to and
// read from files, so both engines' amplification is measured at the same layer.
class CountingLevelDbEnv : public leveldb::EnvWrapper {
 public:
  explicit CountingLevelDbEnv(leveldb::Env* base) : leveldb::EnvWrapper(base) {}

  uint64_t BytesWritten() const { return written_.load(); }
  uint64_t BytesRead() const { return read_.load(); }

  leveldb::Status NewSequentialFile(const std::string& name,
                                    leveldb::SequentialFile** result) override {
    leveldb::SequentialFile* file = nullptr;
    leveldb::Status status = target()->NewSequentialFile(name, &file);
    *result = status.ok() ? new CountedSequential(file, &read_) : nullptr;
    return status;
  }
  leveldb::Status NewRandomAccessFile(const std::string& name,
                                      leveldb::RandomAccessFile** result) override {
    leveldb::RandomAccessFile* file = nullptr;
    leveldb::Status status = target()->NewRandomAccessFile(name, &file);
    *result = status.ok() ? new CountedRandom(file, &read_) : nullptr;
    return status;
  }
  leveldb::Status NewWritableFile(const std::string& name,
                                  leveldb::WritableFile** result) override {
    leveldb::WritableFile* file = nullptr;
    leveldb::Status status = target()->NewWritableFile(name, &file);
    *result = status.ok() ? new CountedWritable(file, &written_) : nullptr;
    return status;
  }
  leveldb::Status NewAppendableFile(const std::string& name,
                                    leveldb::WritableFile** result) override {
    leveldb::WritableFile* file = nullptr;
    leveldb::Status status = target()->NewAppendableFile(name, &file);
    *result = status.ok() ? new CountedWritable(file, &written_) : nullptr;
    return status;
  }

 private:
  // LevelDB's Env hands out raw pointers that the caller deletes, so the wrappers own theirs.
  class CountedSequential : public leveldb::SequentialFile {
   public:
    CountedSequential(leveldb::SequentialFile* base, std::atomic<uint64_t>* read)
        : base_(base), read_(read) {}
    leveldb::Status Read(size_t n, leveldb::Slice* result, char* scratch) override {
      leveldb::Status status = base_->Read(n, result, scratch);
      if (status.ok()) {
        read_->fetch_add(result->size());
      }
      return status;
    }
    leveldb::Status Skip(uint64_t n) override { return base_->Skip(n); }

   private:
    std::unique_ptr<leveldb::SequentialFile> base_;
    std::atomic<uint64_t>* read_;
  };

  class CountedRandom : public leveldb::RandomAccessFile {
   public:
    CountedRandom(leveldb::RandomAccessFile* base, std::atomic<uint64_t>* read)
        : base_(base), read_(read) {}
    leveldb::Status Read(uint64_t offset, size_t n, leveldb::Slice* result,
                         char* scratch) const override {
      leveldb::Status status = base_->Read(offset, n, result, scratch);
      if (status.ok()) {
        read_->fetch_add(result->size());
      }
      return status;
    }

   private:
    std::unique_ptr<leveldb::RandomAccessFile> base_;
    std::atomic<uint64_t>* read_;
  };

  class CountedWritable : public leveldb::WritableFile {
   public:
    CountedWritable(leveldb::WritableFile* base, std::atomic<uint64_t>* written)
        : base_(base), written_(written) {}
    leveldb::Status Append(const leveldb::Slice& data) override {
      written_->fetch_add(data.size());
      return base_->Append(data);
    }
    leveldb::Status Close() override { return base_->Close(); }
    leveldb::Status Flush() override { return base_->Flush(); }
    leveldb::Status Sync() override { return base_->Sync(); }

   private:
    std::unique_ptr<leveldb::WritableFile> base_;
    std::atomic<uint64_t>* written_;
  };

  std::atomic<uint64_t> written_{0};
  std::atomic<uint64_t> read_{0};
};

class LevelDbCursor : public Cursor {
 public:
  explicit LevelDbCursor(leveldb::Iterator* it) : it_(it) {}
  void SeekToFirst() override { it_->SeekToFirst(); }
  void Seek(std::string_view target) override { it_->Seek(ToSlice(target)); }
  void Next() override { it_->Next(); }
  [[nodiscard]] bool Valid() const override { return it_->Valid(); }
  [[nodiscard]] size_t EntryBytes() const override {
    return it_->key().size() + it_->value().size();
  }

 private:
  std::unique_ptr<leveldb::Iterator> it_;
};

class LevelDbStore : public Store {
 public:
  LevelDbStore(const std::string& dir, size_t cache_bytes, bool compress)
      : env_(leveldb::Env::Default()),
        cache_(leveldb::NewLRUCache(cache_bytes)),
        filter_(leveldb::NewBloomFilterPolicy(10)) {
    // Matched to Osprey's defaults where LevelDB has the same knob; LevelDB compresses with
    // snappy, its only codec, where Osprey uses zstd level 1.
    leveldb::Options options;
    options.env = &env_;
    options.create_if_missing = true;
    options.error_if_exists = true;
    options.write_buffer_size = size_t{64} << 20;
    options.max_file_size = size_t{64} << 20;
    options.block_size = 4096;
    options.block_cache = cache_.get();
    options.filter_policy = filter_.get();
    options.compression = compress ? leveldb::kSnappyCompression : leveldb::kNoCompression;
    leveldb::DB* db = nullptr;
    const leveldb::Status status = leveldb::DB::Open(options, dir, &db);
    CHECK(status.ok()) << status.ToString();
    db_.reset(db);
  }

  void Put(std::string_view key, std::string_view value, bool sync) override {
    leveldb::WriteOptions options;
    options.sync = sync;
    const leveldb::Status status = db_->Put(options, ToSlice(key), ToSlice(value));
    CHECK(status.ok()) << status.ToString();
  }
  size_t Get(std::string_view key) override {
    std::string value;
    const leveldb::Status status = db_->Get(leveldb::ReadOptions(), ToSlice(key), &value);
    if (status.IsNotFound()) {
      return 0;
    }
    CHECK(status.ok()) << status.ToString();
    return key.size() + value.size();
  }
  std::unique_ptr<Cursor> NewCursor(bool fill_cache) override {
    leveldb::ReadOptions options;
    options.fill_cache = fill_cache;
    return std::make_unique<LevelDbCursor>(db_->NewIterator(options));
  }
  // LevelDB has no call that waits for compactions, so this waits until it has written
  // nothing for one second.
  void Settle() override {
    uint64_t last = env_.BytesWritten();
    for (int quiet = 0; quiet < 5;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      const uint64_t now = env_.BytesWritten();
      quiet = now == last ? quiet + 1 : 0;
      last = now;
    }
  }
  uint64_t BytesWritten() const override { return env_.BytesWritten(); }
  uint64_t BytesRead() const override { return env_.BytesRead(); }
  std::string Levels() override {
    std::string out;
    for (int level = 0; level < 7; ++level) {
      std::string files;
      db_->GetProperty(absl::StrFormat("leveldb.num-files-at-level%d", level), &files);
      absl::StrAppendFormat(&out, " L%d %s files;", level, files);
    }
    return out;
  }
  int64_t StallMicros() override { return -1; }

 private:
  CountingLevelDbEnv env_;
  std::unique_ptr<leveldb::Cache> cache_;
  std::unique_ptr<const leveldb::FilterPolicy> filter_;
  // Declared last, so the database closes before the cache, filter and env it uses.
  std::unique_ptr<leveldb::DB> db_;
};

}  // namespace

std::unique_ptr<Store> OpenLevelDb(const std::string& dir, size_t cache_bytes, bool compress) {
  return std::make_unique<LevelDbStore>(dir, cache_bytes, compress);
}

}  // namespace osprey::bench
