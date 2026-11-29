#ifndef OSPREY_STORE_MERGING_ITERATOR_H_
#define OSPREY_STORE_MERGING_ITERATOR_H_

#include <cstddef>
#include <memory>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "osprey/store/iterator.h"

namespace osprey::store {

// Merges sorted children into one sorted sequence of internal keys with a binary heap: a min-heap
// of children while moving forward, a max-heap while moving backward. Changing direction
// repositions every other child around the current key, as in LevelDB. If any child fails, the
// merge stops and reports that child's error. Owns its children. One thread.
class MergingIterator : public InternalIterator {
 public:
  explicit MergingIterator(std::vector<std::unique_ptr<InternalIterator>> children);

  [[nodiscard]] bool Valid() const override { return !heap_.empty(); }
  void SeekToFirst() override;
  void SeekToLast() override;
  void Seek(std::string_view target) override;
  void Next() override;
  void Prev() override;
  [[nodiscard]] std::string_view Key() const override { return Current().Key(); }
  [[nodiscard]] std::string_view Value() const override { return Current().Value(); }
  [[nodiscard]] absl::Status ReadStatus() const override;

 private:
  enum class Direction : uint8_t { kForward, kBackward };

  [[nodiscard]] const InternalIterator& Current() const { return *children_[heap_.front()]; }
  // True when child a should come out of the heap after child b.
  [[nodiscard]] bool HeapAfter(size_t a, size_t b) const;
  void RebuildHeap(Direction direction);
  void AdvanceTop();

  std::vector<std::unique_ptr<InternalIterator>> children_;
  // Indexes of the valid children; the front is the current one.
  std::vector<size_t> heap_;
  Direction direction_ = Direction::kForward;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_MERGING_ITERATOR_H_
