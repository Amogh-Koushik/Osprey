#ifndef OSPREY_STORE_TABLE_CACHE_H_
#define OSPREY_STORE_TABLE_CACHE_H_

#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <utility>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "osprey/store/block_cache.h"
#include "osprey/store/env.h"
#include "osprey/store/table.h"

namespace osprey::store {

// Open tables by file number, at most `capacity` of them, least recently used evicted first. A
// caller's shared_ptr keeps an evicted table open until the caller drops it. Thread-safe.
class TableCache {
 public:
  TableCache(std::string dir, Env* env, BlockCache* block_cache, int capacity)
      : dir_(std::move(dir)), env_(env), block_cache_(block_cache), capacity_(capacity) {}

  [[nodiscard]] absl::StatusOr<std::shared_ptr<const Table>> Find(uint64_t number,
                                                                  uint64_t file_size);
  // Called when a table file is deleted.
  void Evict(uint64_t number);

 private:
  using Entry = std::pair<uint64_t, std::shared_ptr<const Table>>;

  [[nodiscard]] absl::StatusOr<std::shared_ptr<const Table>> OpenTable(uint64_t number,
                                                                       uint64_t file_size);

  std::string dir_;
  Env* env_;
  BlockCache* block_cache_;
  int capacity_;
  absl::Mutex mutex_;
  // Most recently used first.
  std::list<Entry> order_ ABSL_GUARDED_BY(mutex_);
  absl::flat_hash_map<uint64_t, std::list<Entry>::iterator> index_ ABSL_GUARDED_BY(mutex_);
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_TABLE_CACHE_H_
