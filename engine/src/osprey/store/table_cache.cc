#include "osprey/store/table_cache.h"

#include <cstdint>
#include <memory>
#include <utility>

#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "osprey/store/env.h"
#include "osprey/store/filename.h"
#include "osprey/store/table.h"

namespace osprey::store {

absl::StatusOr<std::shared_ptr<const Table>> TableCache::OpenTable(uint64_t number,
                                                                   uint64_t file_size) {
  absl::StatusOr<std::unique_ptr<RandomAccessFile>> file =
      env_->NewRandomAccessFile(TableFileName(dir_, number));
  if (!file.ok()) {
    return file.status();
  }
  absl::StatusOr<std::unique_ptr<Table>> table =
      Table::Open(*std::move(file), file_size, block_cache_, number);
  if (!table.ok()) {
    return table.status();
  }
  return std::shared_ptr<const Table>(*std::move(table));
}

absl::StatusOr<std::shared_ptr<const Table>> TableCache::Find(uint64_t number, uint64_t file_size) {
  {
    const absl::MutexLock lock(mutex_);
    if (auto it = index_.find(number); it != index_.end()) {
      order_.splice(order_.begin(), order_, it->second);
      return it->second->second;
    }
  }
  // Opened without the lock, so a slow open does not block lookups of other tables. Two threads
  // may open the same table at once; the second insert keeps the first one's table.
  absl::StatusOr<std::shared_ptr<const Table>> opened = OpenTable(number, file_size);
  if (!opened.ok()) {
    return opened.status();
  }
  const absl::MutexLock lock(mutex_);
  if (auto it = index_.find(number); it != index_.end()) {
    return it->second->second;
  }
  order_.emplace_front(number, *opened);
  index_[number] = order_.begin();
  while (std::cmp_greater(order_.size(), capacity_)) {
    index_.erase(order_.back().first);
    order_.pop_back();
  }
  return *std::move(opened);
}

void TableCache::Evict(uint64_t number) {
  const absl::MutexLock lock(mutex_);
  if (auto it = index_.find(number); it != index_.end()) {
    order_.erase(it->second);
    index_.erase(it);
  }
}

}  // namespace osprey::store
