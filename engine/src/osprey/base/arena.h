#ifndef OSPREY_BASE_ARENA_H_
#define OSPREY_BASE_ARENA_H_

#include <atomic>
#include <cstddef>
#include <memory>
#include <vector>

namespace osprey {

// Hands out memory by bumping a pointer through 4 KiB blocks and frees it all when destroyed, so
// a memtable pays for one allocation per block instead of one per entry. Allocation is for a
// single thread at a time; MemoryUsage may be read from any thread.
class Arena {
 public:
  static constexpr size_t kBlockBytes = 4096;

  Arena() = default;
  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;
  Arena(Arena&&) = delete;
  Arena& operator=(Arena&&) = delete;
  ~Arena() = default;

  // `bytes` must be positive. The memory lives as long as the arena.
  char* Allocate(size_t bytes);
  // As Allocate, aligned for any pointer-sized type.
  char* AllocateAligned(size_t bytes);

  // Bytes held, including the unused tail of the current block and per-block bookkeeping.
  [[nodiscard]] size_t MemoryUsage() const { return memory_usage_.load(std::memory_order_relaxed); }

 private:
  char* AllocateFallback(size_t bytes);
  char* AllocateNewBlock(size_t bytes);

  char* next_ = nullptr;
  size_t remaining_ = 0;
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays): raw byte blocks.
  std::vector<std::unique_ptr<char[]>> blocks_;
  std::atomic<size_t> memory_usage_{0};
};

}  // namespace osprey

#endif  // OSPREY_BASE_ARENA_H_
