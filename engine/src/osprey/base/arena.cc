#include "osprey/base/arena.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "absl/log/check.h"

namespace osprey {
namespace {

// A request this large gets its own block, so it never wastes the rest of a shared block.
constexpr size_t kOwnBlockThreshold = Arena::kBlockBytes / 4;

}  // namespace

char* Arena::Allocate(size_t bytes) {
  CHECK_GT(bytes, 0U);
  if (bytes <= remaining_) {
    next_ += bytes;
    remaining_ -= bytes;
    return next_ - bytes;
  }
  return AllocateFallback(bytes);
}

char* Arena::AllocateAligned(size_t bytes) {
  constexpr size_t kAlign = alignof(void*);
  const size_t misalignment = reinterpret_cast<uintptr_t>(next_) & (kAlign - 1);
  const size_t padding = misalignment == 0 ? 0 : kAlign - misalignment;
  if (bytes + padding <= remaining_) {
    next_ += bytes + padding;
    remaining_ -= bytes + padding;
    return next_ - bytes;
  }
  // New blocks come from operator new[], which aligns for any fundamental type.
  return AllocateFallback(bytes);
}

char* Arena::AllocateFallback(size_t bytes) {
  if (bytes > kOwnBlockThreshold) {
    return AllocateNewBlock(bytes);
  }
  next_ = AllocateNewBlock(kBlockBytes);
  remaining_ = kBlockBytes - bytes;
  next_ += bytes;
  return next_ - bytes;
}

char* Arena::AllocateNewBlock(size_t bytes) {
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays): a raw byte block.
  blocks_.push_back(std::make_unique_for_overwrite<char[]>(bytes));
  memory_usage_.fetch_add(bytes + sizeof(char*), std::memory_order_relaxed);
  return blocks_.back().get();
}

}  // namespace osprey
