#include "osprey/store/db.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "osprey/store/db_iterator.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/filename.h"
#include "osprey/store/iterator.h"
#include "osprey/store/log_reader.h"
#include "osprey/store/log_writer.h"
#include "osprey/store/memtable.h"
#include "osprey/store/merging_iterator.h"
#include "osprey/store/options.h"
#include "osprey/store/table.h"
#include "osprey/store/table_builder.h"
#include "osprey/store/version_edit.h"
#include "osprey/store/version_set.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

constexpr int kBlockCacheShards = 16;
// Group commit: a group holds at most 1 MiB, and a group led by a small batch grows by at most
// 128 KiB, so one tiny write is not delayed behind a large group.
constexpr size_t kMaxGroupBytes = size_t{1} << 20;
constexpr size_t kSmallBatchBytes = size_t{128} << 10;

absl::Status InsertInto(const WriteBatch& batch, MemTable& mem) {
  SequenceNumber sequence = batch.Sequence();
  return batch.ForEach([&](ValueType type, std::string_view key, std::string_view value) {
    mem.Add(sequence++, type, key, value);
  });
}

}  // namespace

struct Db::Writer {
  WriteBatch* batch = nullptr;
  bool sync = false;
  bool done = false;
  absl::Status status;
  absl::CondVar cv;
};

Db::Db(const DbOptions& options, std::string dir)
    : options_(options),
      dir_(std::move(dir)),
      env_(options.env),
      block_cache_(options.block_cache_bytes, kBlockCacheShards),
      table_cache_(dir_, env_, &block_cache_, options.max_open_tables),
      versions_(dir_, env_),
      mem_(std::make_shared<MemTable>()) {}

absl::StatusOr<std::unique_ptr<Db>> Db::Open(const DbOptions& options, const std::string& dir) {
  if (options.env == nullptr) {
    return absl::InvalidArgumentError("DbOptions::env is required");
  }
  if (options.create_if_missing) {
    if (absl::Status status = options.env->CreateDir(dir); !status.ok()) {
      return status;
    }
  }
  absl::StatusOr<std::unique_ptr<FileLock>> lock = options.env->LockFile(LockFileName(dir));
  if (!lock.ok()) {
    return lock.status();
  }
  // The constructor is private, so make_unique cannot call it.
  std::unique_ptr<Db> db(new Db(options, dir));
  db->lock_ = *std::move(lock);
  {
    const absl::MutexLock guard(db->mutex_);
    if (absl::Status status = db->Recover(); !status.ok()) {
      return status;
    }
  }
  db->background_thread_ = std::thread([raw = db.get()] { raw->BackgroundLoop(); });
  return db;
}

Db::~Db() {
  {
    const absl::MutexLock lock(mutex_);
    shutting_down_ = true;
    work_cv_.Signal();
  }
  if (background_thread_.joinable()) {
    background_thread_.join();
  }
}

absl::Status Db::Recover() {
  if (absl::Status status = versions_.Recover(options_.create_if_missing); !status.ok()) {
    return status;
  }
  absl::StatusOr<std::vector<std::string>> children = env_->GetChildren(dir_);
  if (!children.ok()) {
    return children.status();
  }
  std::vector<uint64_t> logs;
  for (const std::string& name : *children) {
    if (const std::optional<ParsedFileName> parsed = ParseFileName(name); parsed.has_value()) {
      versions_.MarkFileNumberUsed(parsed->number);
      if (parsed->type == FileType::kLog && parsed->number >= versions_.LogNumber()) {
        logs.push_back(parsed->number);
      }
    }
  }
  std::ranges::sort(logs);
  VersionEdit edit;
  auto mem = std::make_shared<MemTable>();
  SequenceNumber max_sequence = versions_.LastSequence();
  for (size_t i = 0; i < logs.size(); ++i) {
    if (absl::Status status = ReplayLog(logs[i], i + 1 == logs.size(), edit, mem, max_sequence);
        !status.ok()) {
      return status;
    }
  }
  // Replayed logs are never appended to again: their contents go to level 0 and a new log
  // starts, so each log file is written by exactly one Db.
  if (mem->ApproximateMemoryUsage() > 0) {
    absl::StatusOr<FileMetaData> table = WriteLevel0Table(*mem, versions_.NewFileNumber());
    if (!table.ok()) {
      return table.status();
    }
    if (table->size > 0) {
      edit.new_files.emplace_back(0, *std::move(table));
    }
  }
  if (absl::Status status = StartLog(); !status.ok()) {
    return status;
  }
  edit.log_number = log_number_;
  edit.last_sequence = max_sequence;
  if (absl::Status status = versions_.LogAndApply(edit); !status.ok()) {
    return status;
  }
  RemoveObsoleteFiles();
  return absl::OkStatus();
}

absl::Status Db::ReplayLog(uint64_t number, bool is_last, VersionEdit& edit,
                           std::shared_ptr<MemTable>& mem, SequenceNumber& max_sequence) {
  absl::StatusOr<std::unique_ptr<SequentialFile>> file =
      env_->NewSequentialFile(LogFileName(dir_, number));
  if (!file.ok()) {
    return file.status();
  }
  LogReader reader(*std::move(file));
  while (true) {
    absl::StatusOr<std::optional<std::string>> record = reader.ReadRecord();
    if (!record.ok()) {
      return record.status();
    }
    if (!record->has_value()) {
      break;
    }
    absl::StatusOr<WriteBatch> batch = WriteBatch::FromContents(**std::move(record));
    if (!batch.ok()) {
      return batch.status();
    }
    if (absl::Status status = InsertInto(*batch, *mem); !status.ok()) {
      return status;
    }
    if (batch->Count() > 0) {
      max_sequence = std::max(max_sequence, batch->Sequence() + batch->Count() - 1);
    }
    if (mem->ApproximateMemoryUsage() >= options_.write_buffer_bytes) {
      absl::StatusOr<FileMetaData> table = WriteLevel0Table(*mem, versions_.NewFileNumber());
      if (!table.ok()) {
        return table.status();
      }
      edit.new_files.emplace_back(0, *std::move(table));
      mem = std::make_shared<MemTable>();
    }
  }
  // An older log was synced before the next one started (MakeRoomForWrite), so damage there is
  // corruption, not a torn tail, and synced writes after it would otherwise be silently lost.
  if (reader.TailWasTorn() && !is_last) {
    return absl::DataLossError(
        absl::StrCat(LogFileName(dir_, number), ": damaged record before the end of an old log"));
  }
  return absl::OkStatus();
}

absl::Status Db::StartLog() {
  const uint64_t number = versions_.NewFileNumber();
  absl::StatusOr<std::unique_ptr<WritableFile>> file =
      env_->NewWritableFile(LogFileName(dir_, number));
  if (!file.ok()) {
    return file.status();
  }
  if (absl::Status status = env_->SyncDir(dir_); !status.ok()) {
    return status;
  }
  log_ = std::make_unique<LogWriter>(*std::move(file));
  log_number_ = number;
  return absl::OkStatus();
}

absl::StatusOr<FileMetaData> Db::WriteLevel0Table(const MemTable& mem, uint64_t number) {
  const std::string path = TableFileName(dir_, number);
  absl::StatusOr<std::unique_ptr<WritableFile>> file = env_->NewWritableFile(path);
  if (!file.ok()) {
    return file.status();
  }
  FileMetaData meta;
  meta.number = number;
  TableBuilder builder(options_.table, file->get());
  MemTable::Iterator it(&mem);
  for (it.SeekToFirst(); it.Valid(); it.Next()) {
    if (meta.smallest.empty()) {
      meta.smallest.assign(it.InternalKey());
    }
    meta.largest.assign(it.InternalKey());
    builder.Add(it.InternalKey(), it.Value());
  }
  if (absl::Status status = builder.Finish(); !status.ok()) {
    return status;
  }
  if (absl::Status status = (*file)->Sync(); !status.ok()) {
    return status;
  }
  if (absl::Status status = (*file)->Close(); !status.ok()) {
    return status;
  }
  // The manifest will name this file, so its directory entry must be durable first.
  if (absl::Status status = env_->SyncDir(dir_); !status.ok()) {
    return status;
  }
  meta.size = builder.FileSize();
  return meta;
}

absl::Status Db::Put(const WriteOptions& options, std::string_view key, std::string_view value) {
  WriteBatch batch;
  batch.Put(key, value);
  return Write(options, &batch);
}

absl::Status Db::Delete(const WriteOptions& options, std::string_view key) {
  WriteBatch batch;
  batch.Delete(key);
  return Write(options, &batch);
}

absl::Status Db::Write(const WriteOptions& options, WriteBatch* batch) {
  Writer writer;
  writer.batch = batch;
  writer.sync = options.sync;
  const absl::MutexLock lock(mutex_);
  writers_.push_back(&writer);
  while (!writer.done && &writer != writers_.front()) {
    writer.cv.Wait(&mutex_);
  }
  if (writer.done) {
    return writer.status;
  }
  absl::Status status = MakeRoomForWrite();
  const Writer* last_writer = &writer;
  if (status.ok()) {
    WriteBatch* group = BuildBatchGroup(last_writer);
    group->SetSequence(versions_.LastSequence() + 1);
    const SequenceNumber last_sequence = versions_.LastSequence() + group->Count();
    // Only the leader replaces the log and the memtable, and the next leader waits until this
    // one leaves the queue, so both stay valid while the mutex is released.
    LogWriter* log = log_.get();
    MemTable* mem = mem_.get();
    mutex_.unlock();
    status = log->AddRecord(group->Contents());
    if (status.ok() && writer.sync) {
      status = log->Sync();
    }
    const bool log_failed = !status.ok();
    if (status.ok()) {
      status = InsertInto(*group, *mem);
    }
    mutex_.lock();
    if (log_failed) {
      // A partly written record would make the reader stop there and drop every later record,
      // so no further write may be acknowledged.
      background_error_ = status;
    }
    if (group == &group_batch_) {
      group_batch_.Clear();
    }
    if (status.ok()) {
      // Published after the insert, so a reader never sees part of a batch.
      versions_.SetLastSequence(last_sequence);
    }
  }
  while (true) {
    Writer* ready = writers_.front();
    writers_.pop_front();
    if (ready != &writer) {
      ready->status = status;
      ready->done = true;
      ready->cv.Signal();
    }
    if (ready == last_writer) {
      break;
    }
  }
  if (!writers_.empty()) {
    writers_.front()->cv.Signal();
  }
  return status;
}

WriteBatch* Db::BuildBatchGroup(const Writer*& last) {
  const Writer* const first = writers_.front();
  WriteBatch* result = first->batch;
  const size_t first_bytes = first->batch->Contents().size();
  // A small write is not held back behind a large group.
  const size_t max_bytes =
      first_bytes <= kSmallBatchBytes ? first_bytes + kSmallBatchBytes : kMaxGroupBytes;
  size_t bytes = first_bytes;
  last = first;
  for (auto it = writers_.begin() + 1; it != writers_.end(); ++it) {
    const Writer* const next = *it;
    // A sync write would make this non-sync group wait for a sync nobody in it asked for.
    if (next->sync && !first->sync) {
      break;
    }
    bytes += next->batch->Contents().size() - WriteBatch::kHeaderBytes;
    if (bytes > max_bytes) {
      break;
    }
    if (result == first->batch) {
      // The caller's batch is left untouched; the group is built in a buffer the Db owns.
      group_batch_.Clear();
      group_batch_.Append(*first->batch);
      result = &group_batch_;
    }
    result->Append(*next->batch);
    last = next;
  }
  return result;
}

absl::Status Db::MakeRoomForWrite() {
  while (true) {
    if (!background_error_.ok()) {
      return background_error_;
    }
    if (mem_->ApproximateMemoryUsage() < options_.write_buffer_bytes) {
      return absl::OkStatus();
    }
    if (imm_ != nullptr) {
      // Both memtables are full: wait for the flush. This is the only write stall until
      // compaction adds the level-0 limits.
      flush_done_cv_.Wait(&mutex_);
      continue;
    }
    // Syncing the old log first makes every older log complete on disk, so recovery can treat
    // damage in one as corruption, and what survives a crash is always a prefix of the writes.
    if (absl::Status status = log_->Sync(); !status.ok()) {
      background_error_ = status;
      return status;
    }
    if (absl::Status status = log_->Close(); !status.ok()) {
      background_error_ = status;
      return status;
    }
    if (absl::Status status = StartLog(); !status.ok()) {
      background_error_ = status;
      return status;
    }
    imm_ = std::move(mem_);
    mem_ = std::make_shared<MemTable>();
    work_cv_.Signal();
  }
}

void Db::BackgroundLoop() {
  const absl::MutexLock lock(mutex_);
  while (true) {
    while (!shutting_down_ && (imm_ == nullptr || !background_error_.ok())) {
      work_cv_.Wait(&mutex_);
    }
    if (shutting_down_) {
      return;
    }
    if (const absl::Status status = FlushImmutable(); !status.ok()) {
      background_error_ = status;
    }
    flush_done_cv_.SignalAll();
  }
}

absl::Status Db::FlushImmutable() {
  const std::shared_ptr<const MemTable> imm = imm_;
  const uint64_t number = versions_.NewFileNumber();
  pending_outputs_.insert(number);
  mutex_.unlock();
  absl::StatusOr<FileMetaData> table = WriteLevel0Table(*imm, number);
  mutex_.lock();
  absl::Status status = table.status();
  if (status.ok()) {
    VersionEdit edit;
    // The flushed memtable's data now lives in the table, so only the current log is needed.
    edit.log_number = log_number_;
    edit.new_files.emplace_back(0, *std::move(table));
    status = versions_.LogAndApply(edit);
  }
  pending_outputs_.erase(number);
  if (!status.ok()) {
    return status;
  }
  imm_ = nullptr;
  RemoveObsoleteFiles();
  return absl::OkStatus();
}

void Db::RemoveObsoleteFiles() {
  absl::StatusOr<std::vector<std::string>> children = env_->GetChildren(dir_);
  if (!children.ok()) {
    // Leftover files waste space but are harmless; the next call retries.
    return;
  }
  const std::set<uint64_t> live = versions_.LiveFiles();
  for (const std::string& name : *children) {
    const std::optional<ParsedFileName> parsed = ParseFileName(name);
    if (!parsed.has_value()) {
      continue;
    }
    bool keep = true;
    switch (parsed->type) {
      case FileType::kLog:
        keep = parsed->number >= versions_.LogNumber();
        break;
      case FileType::kManifest:
        keep = parsed->number >= versions_.ManifestNumber();
        break;
      case FileType::kTable:
        keep = live.contains(parsed->number) || pending_outputs_.contains(parsed->number);
        break;
      case FileType::kTemp:
        keep = pending_outputs_.contains(parsed->number);
        break;
      case FileType::kCurrent:
      case FileType::kLock:
        break;
    }
    if (keep) {
      continue;
    }
    if (parsed->type == FileType::kTable) {
      table_cache_.Evict(parsed->number);
    }
    // A file that cannot be removed now is removed by a later call.
    env_->RemoveFile(absl::StrCat(dir_, "/", name)).IgnoreError();
  }
}

Db::ReadState Db::CurrentReadState() {
  const absl::MutexLock lock(mutex_);
  return ReadState{.snapshot = versions_.LastSequence(),
                   .mem = mem_,
                   .imm = imm_,
                   .version = versions_.Current()};
}

absl::StatusOr<std::optional<MemTable::Lookup>> Db::GetFromTable(const FileMetaData& file,
                                                                 std::string_view key,
                                                                 SequenceNumber snapshot,
                                                                 const ReadOptions& options) {
  absl::StatusOr<std::shared_ptr<const Table>> table = table_cache_.Find(file.number, file.size);
  if (!table.ok()) {
    return table.status();
  }
  if (!(*table)->KeyMayMatch(key)) {
    return std::nullopt;
  }
  std::string target;
  AppendInternalKey(key, snapshot, ValueType::kValue, target);
  const std::unique_ptr<InternalIterator> it = (*table)->NewIterator(options);
  it->Seek(target);
  if (!it->Valid()) {
    if (absl::Status status = it->ReadStatus(); !status.ok()) {
      return status;
    }
    return std::nullopt;
  }
  absl::StatusOr<ParsedInternalKey> found = ParseInternalKey(it->Key());
  if (!found.ok()) {
    return found.status();
  }
  if (found->user_key != key) {
    return std::nullopt;
  }
  if (found->type == ValueType::kDeletion) {
    return MemTable::Lookup{.deleted = true, .value = {}};
  }
  return MemTable::Lookup{.deleted = false, .value = std::string(it->Value())};
}

absl::StatusOr<std::string> Db::Get(const ReadOptions& options, std::string_view key) {
  const ReadState state = CurrentReadState();
  std::optional<MemTable::Lookup> found = state.mem->Get(key, state.snapshot);
  if (!found.has_value() && state.imm != nullptr) {
    found = state.imm->Get(key, state.snapshot);
  }
  // Level 0 files may overlap, so newest (highest number) first; deeper levels hold at most one
  // file whose range covers the key.
  std::vector<const FileMetaData*> candidates;
  if (!found.has_value()) {
    for (const FileMetaData& file : std::views::reverse(state.version->Files(0))) {
      if (ExtractUserKey(file.smallest) <= key && key <= ExtractUserKey(file.largest)) {
        candidates.push_back(&file);
      }
    }
    for (int level = 1; level < kNumLevels; ++level) {
      const std::vector<FileMetaData>& files = state.version->Files(level);
      auto file = std::ranges::partition_point(
          files, [key](const FileMetaData& f) { return ExtractUserKey(f.largest) < key; });
      if (file != files.end() && ExtractUserKey(file->smallest) <= key) {
        candidates.push_back(&*file);
      }
    }
  }
  for (const FileMetaData* file : candidates) {
    absl::StatusOr<std::optional<MemTable::Lookup>> lookup =
        GetFromTable(*file, key, state.snapshot, options);
    if (!lookup.ok()) {
      return lookup.status();
    }
    if (lookup->has_value()) {
      found = **std::move(lookup);
      break;
    }
  }
  if (!found.has_value() || found->deleted) {
    return absl::NotFoundError("key not found");
  }
  return std::move(found->value);
}

std::unique_ptr<InternalIterator> Db::NewIterator(const ReadOptions& options) {
  ReadState state = CurrentReadState();
  std::vector<std::unique_ptr<InternalIterator>> children;
  children.push_back(NewMemTableIterator(state.mem));
  if (state.imm != nullptr) {
    children.push_back(NewMemTableIterator(state.imm));
  }
  for (int level = 0; level < kNumLevels; ++level) {
    for (const FileMetaData& file : state.version->Files(level)) {
      absl::StatusOr<std::shared_ptr<const Table>> table =
          table_cache_.Find(file.number, file.size);
      children.push_back(table.ok() ? NewTableIterator(*std::move(table), options)
                                    : NewErrorIterator(table.status()));
    }
  }
  return NewDbIterator(std::make_unique<MergingIterator>(std::move(children)), state.snapshot,
                       std::move(state.version));
}

int Db::NumFilesAtLevel(int level) {
  const absl::MutexLock lock(mutex_);
  return versions_.Current()->NumFiles(level);
}

}  // namespace osprey::store
