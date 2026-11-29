#include "osprey/store/merging_iterator.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/iterator.h"

namespace osprey::store {

MergingIterator::MergingIterator(std::vector<std::unique_ptr<InternalIterator>> children)
    : children_(std::move(children)) {}

bool MergingIterator::HeapAfter(size_t a, size_t b) const {
  const int order = InternalKeyComparator{}(children_[a]->Key(), children_[b]->Key());
  // std::make_heap puts the greatest element first, so "after" is the reverse of the wanted order.
  return direction_ == Direction::kForward ? order > 0 : order < 0;
}

void MergingIterator::RebuildHeap(Direction direction) {
  direction_ = direction;
  heap_.clear();
  for (size_t i = 0; i < children_.size(); ++i) {
    if (!children_[i]->ReadStatus().ok()) {
      // A failed child could hide keys, so the merge stops rather than skipping it.
      heap_.clear();
      return;
    }
    if (children_[i]->Valid()) {
      heap_.push_back(i);
    }
  }
  std::ranges::make_heap(heap_, [this](size_t a, size_t b) { return HeapAfter(a, b); });
}

void MergingIterator::SeekToFirst() {
  for (const std::unique_ptr<InternalIterator>& child : children_) {
    child->SeekToFirst();
  }
  RebuildHeap(Direction::kForward);
}

void MergingIterator::SeekToLast() {
  for (const std::unique_ptr<InternalIterator>& child : children_) {
    child->SeekToLast();
  }
  RebuildHeap(Direction::kBackward);
}

void MergingIterator::Seek(std::string_view target) {
  for (const std::unique_ptr<InternalIterator>& child : children_) {
    child->Seek(target);
  }
  RebuildHeap(Direction::kForward);
}

void MergingIterator::AdvanceTop() {
  auto after = [this](size_t a, size_t b) { return HeapAfter(a, b); };
  std::ranges::pop_heap(heap_, after);
  const size_t moved = heap_.back();
  if (!children_[moved]->ReadStatus().ok()) {
    heap_.clear();
    return;
  }
  if (children_[moved]->Valid()) {
    std::ranges::push_heap(heap_, after);
  } else {
    heap_.pop_back();
  }
}

void MergingIterator::Next() {
  CHECK(Valid());
  const size_t current = heap_.front();
  if (direction_ == Direction::kBackward) {
    // Every other child must move to its first key after the current one.
    const std::string key(children_[current]->Key());
    for (size_t i = 0; i < children_.size(); ++i) {
      if (i == current) {
        continue;
      }
      children_[i]->Seek(key);
      if (children_[i]->Valid() && InternalKeyComparator{}(children_[i]->Key(), key) == 0) {
        children_[i]->Next();
      }
    }
    children_[current]->Next();
    RebuildHeap(Direction::kForward);
    return;
  }
  children_[current]->Next();
  AdvanceTop();
}

void MergingIterator::Prev() {
  CHECK(Valid());
  const size_t current = heap_.front();
  if (direction_ == Direction::kForward) {
    // Every other child must move to its last key before the current one.
    const std::string key(children_[current]->Key());
    for (size_t i = 0; i < children_.size(); ++i) {
      if (i == current) {
        continue;
      }
      children_[i]->Seek(key);
      if (children_[i]->Valid()) {
        children_[i]->Prev();
      } else {
        children_[i]->SeekToLast();
      }
    }
    children_[current]->Prev();
    RebuildHeap(Direction::kBackward);
    return;
  }
  children_[current]->Prev();
  AdvanceTop();
}

absl::Status MergingIterator::ReadStatus() const {
  for (const std::unique_ptr<InternalIterator>& child : children_) {
    if (absl::Status status = child->ReadStatus(); !status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

}  // namespace osprey::store
