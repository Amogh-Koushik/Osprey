#include "osprey/store/block_cache.h"

#include <atomic>
#include <cstddef>
#include <memory>
#include <utility>

#include "absl/hash/hash.h"
#include "absl/log/check.h"
#include "absl/synchronization/mutex.h"
#include "osprey/store/block.h"

namespace osprey::store {

BlockCache::BlockCache(size_t capacity_bytes, int shards)
    : shard_capacity_(capacity_bytes / static_cast<size_t>(shards)) {
  CHECK_GT(shards, 0);
  for (int i = 0; i < shards; ++i) {
    shards_.push_back(std::make_unique<Shard>());
  }
}

BlockCache::Shard& BlockCache::ShardFor(const Key& key) {
  return *shards_[absl::Hash<Key>{}(key) % shards_.size()];
}

std::shared_ptr<const Block> BlockCache::Lookup(const Key& key) {
  Shard& shard = ShardFor(key);
  const absl::MutexLock lock(shard.mutex);
  auto found = shard.index.find(key);
  if (found == shard.index.end()) {
    misses_.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
  }
  hits_.fetch_add(1, std::memory_order_relaxed);
  shard.order.splice(shard.order.begin(), shard.order, found->second);
  return found->second->second;
}

void BlockCache::Insert(const Key& key, std::shared_ptr<const Block> block) {
  Shard& shard = ShardFor(key);
  const size_t charge = block->Size();
  const absl::MutexLock lock(shard.mutex);
  if (auto found = shard.index.find(key); found != shard.index.end()) {
    // Two readers missed the same block at once; keep the copy already cached.
    return;
  }
  shard.order.emplace_front(key, std::move(block));
  shard.index[key] = shard.order.begin();
  shard.usage += charge;
  while (shard.usage > shard_capacity_ && shard.order.size() > 1) {
    const auto& [old_key, old_block] = shard.order.back();
    shard.usage -= old_block->Size();
    shard.index.erase(old_key);
    shard.order.pop_back();
  }
}

size_t BlockCache::Usage() const {
  size_t total = 0;
  for (const std::unique_ptr<Shard>& shard : shards_) {
    const absl::MutexLock lock(shard->mutex);
    total += shard->usage;
  }
  return total;
}

}  // namespace osprey::store
