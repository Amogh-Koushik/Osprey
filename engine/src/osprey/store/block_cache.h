#ifndef OSPREY_STORE_BLOCK_CACHE_H_
#define OSPREY_STORE_BLOCK_CACHE_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <utility>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/synchronization/mutex.h"
#include "osprey/store/block.h"

namespace osprey::store {

// A sharded LRU cache of uncompressed blocks, charged by block size. Values are shared, so a block
// evicted while a reader uses it lives until the reader lets go. Thread-safe; each shard has its
// own lock, so readers of different blocks rarely wait for each other.
class BlockCache {
 public:
  struct Key {
    uint64_t file = 0;
    uint64_t offset = 0;

    friend bool operator==(const Key&, const Key&) = default;
    template <typename H>
    friend H AbslHashValue(H state, const Key& key) {
      return H::combine(std::move(state), key.file, key.offset);
    }
  };

  BlockCache(size_t capacity_bytes, int shards);

  [[nodiscard]] std::shared_ptr<const Block> Lookup(const Key& key);
  void Insert(const Key& key, std::shared_ptr<const Block> block);

  [[nodiscard]] size_t Usage() const;
  [[nodiscard]] uint64_t Hits() const { return hits_.load(std::memory_order_relaxed); }
  [[nodiscard]] uint64_t Misses() const { return misses_.load(std::memory_order_relaxed); }

 private:
  struct Shard {
    using Entry = std::pair<Key, std::shared_ptr<const Block>>;

    absl::Mutex mutex;
    // Most recently used at the front.
    std::list<Entry> order ABSL_GUARDED_BY(mutex);
    absl::flat_hash_map<Key, std::list<Entry>::iterator> index ABSL_GUARDED_BY(mutex);
    size_t usage ABSL_GUARDED_BY(mutex) = 0;
  };

  Shard& ShardFor(const Key& key);

  size_t shard_capacity_;
  std::vector<std::unique_ptr<Shard>> shards_;
  std::atomic<uint64_t> hits_{0};
  std::atomic<uint64_t> misses_{0};
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_BLOCK_CACHE_H_
