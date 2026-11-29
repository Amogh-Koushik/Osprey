#ifndef OSPREY_STORE_DB_H_
#define OSPREY_STORE_DB_H_

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>

#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "osprey/store/block_cache.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/iterator.h"
#include "osprey/store/log_writer.h"
#include "osprey/store/memtable.h"
#include "osprey/store/options.h"
#include "osprey/store/table_cache.h"
#include "osprey/store/version_edit.h"
#include "osprey/store/version_set.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {

// A key-value store: an LSM tree with a write-ahead log, a memtable, level-0 tables written by a
// background flush, and a manifest of versions. Thread-safe. One mutex guards the writer queue, the
// memtable pointers and the version set; reads copy those pointers under it and then search without
// it.
class Db {
 public:
  // Takes the directory's lock file, replays its logs into a level-0 table and starts a new log.
  // Unavailable if another Db holds the directory; NotFound if it holds no database and
  // `create_if_missing` is false.
  [[nodiscard]] static absl::StatusOr<std::unique_ptr<Db>> Open(const DbOptions& options,
                                                                const std::string& dir);

  Db(const Db&) = delete;
  Db& operator=(const Db&) = delete;
  Db(Db&&) = delete;
  Db& operator=(Db&&) = delete;
  // Stops the background thread. Writes not yet flushed stay in the log and are replayed by the
  // next Open.
  ~Db();

  [[nodiscard]] absl::Status Put(const WriteOptions& options, std::string_view key,
                                 std::string_view value);
  [[nodiscard]] absl::Status Delete(const WriteOptions& options, std::string_view key);
  // Atomic: after a crash either every record of the batch is present or none is. Stamps the
  // batch with its sequence number.
  [[nodiscard]] absl::Status Write(const WriteOptions& options, WriteBatch* batch);
  // NotFound if the key is absent or deleted.
  [[nodiscard]] absl::StatusOr<std::string> Get(const ReadOptions& options, std::string_view key);
  // Over user keys, at the state when it was created; later writes are not seen.
  [[nodiscard]] std::unique_ptr<InternalIterator> NewIterator(const ReadOptions& options);
  [[nodiscard]] int NumFilesAtLevel(int level);

 private:
  struct Writer;
  // What a read needs, copied under the mutex so the read itself runs without it.
  struct ReadState {
    SequenceNumber snapshot = 0;
    std::shared_ptr<const MemTable> mem;
    std::shared_ptr<const MemTable> imm;
    std::shared_ptr<const Version> version;
  };

  Db(const DbOptions& options, std::string dir);

  [[nodiscard]] absl::Status Recover() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  [[nodiscard]] absl::Status ReplayLog(uint64_t number, bool is_last, VersionEdit& edit,
                                       std::shared_ptr<MemTable>& mem, SequenceNumber& max_sequence)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  // Creates and directory-syncs a new log, so records synced into it survive a crash.
  [[nodiscard]] absl::Status StartLog() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  // Writes, syncs and directory-syncs a level-0 table; no lock needed, the memtable is immutable.
  [[nodiscard]] absl::StatusOr<FileMetaData> WriteLevel0Table(const MemTable& mem, uint64_t number);

  [[nodiscard]] absl::Status MakeRoomForWrite() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  // Merges the batches of the writers behind the leader into one, never folding a sync write into
  // a non-sync group, and sets `last` to the last writer merged.
  [[nodiscard]] WriteBatch* BuildBatchGroup(const Writer*& last)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  void BackgroundLoop() ABSL_LOCKS_EXCLUDED(mutex_);
  [[nodiscard]] absl::Status FlushImmutable() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);
  void RemoveObsoleteFiles() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mutex_);

  [[nodiscard]] ReadState CurrentReadState() ABSL_LOCKS_EXCLUDED(mutex_);
  [[nodiscard]] absl::StatusOr<std::optional<MemTable::Lookup>> GetFromTable(
      const FileMetaData& file, std::string_view key, SequenceNumber snapshot,
      const ReadOptions& options);

  const DbOptions options_;
  const std::string dir_;
  Env* const env_;
  std::unique_ptr<FileLock> lock_;
  BlockCache block_cache_;
  TableCache table_cache_;

  absl::Mutex mutex_;
  absl::CondVar work_cv_;
  absl::CondVar flush_done_cv_;
  VersionSet versions_ ABSL_GUARDED_BY(mutex_);
  // Replaced only by the leader of a write group, which also inserts into it without the mutex.
  std::shared_ptr<MemTable> mem_ ABSL_GUARDED_BY(mutex_);
  std::shared_ptr<const MemTable> imm_ ABSL_GUARDED_BY(mutex_);
  // Used without the mutex by the leader of a write group, the only thread that replaces it.
  std::unique_ptr<LogWriter> log_ ABSL_GUARDED_BY(mutex_);
  uint64_t log_number_ ABSL_GUARDED_BY(mutex_) = 0;
  std::deque<Writer*> writers_ ABSL_GUARDED_BY(mutex_);
  WriteBatch group_batch_ ABSL_GUARDED_BY(mutex_);
  // Table numbers being written, which RemoveObsoleteFiles must keep.
  std::set<uint64_t> pending_outputs_ ABSL_GUARDED_BY(mutex_);
  // Set when a log write or flush fails; every later write returns it.
  absl::Status background_error_ ABSL_GUARDED_BY(mutex_);
  bool shutting_down_ ABSL_GUARDED_BY(mutex_) = false;
  std::thread background_thread_;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_DB_H_
