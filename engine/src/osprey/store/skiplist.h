#ifndef OSPREY_STORE_SKIPLIST_H_
#define OSPREY_STORE_SKIPLIST_H_

#include <array>
#include <atomic>
#include <cstdint>
#include <new>

#include "absl/log/check.h"
#include "osprey/base/arena.h"

namespace osprey::store {

// An ordered set kept in an arena, used as the memtable index. Insert is for one thread at a
// time (callers serialize writers); reads and iteration may run in any number of threads at the
// same time as an insert, without locks: a node is fully built before a release store publishes
// it, and readers follow links with acquire loads. Entries are never removed; the arena frees them
// together. `Comparator` returns a negative, zero or positive int, like strcmp. Does not own the
// arena.
template <typename Key, class Comparator>
class SkipList {
  struct Node;

 public:
  SkipList(Comparator compare, Arena* arena);

  // `key` must not compare equal to any key already present.
  void Insert(const Key& key);
  [[nodiscard]] bool Contains(const Key& key) const;

  // Iterates over a list that may be growing; it sees every key inserted before its position.
  class Iterator {
   public:
    explicit Iterator(const SkipList* list) : list_(list) {}

    [[nodiscard]] bool Valid() const { return node_ != nullptr; }
    [[nodiscard]] const Key& CurrentKey() const { return node_->key; }
    void Next() { node_ = node_->Next(0); }
    void Prev() {
      node_ = list_->FindLessThan(node_->key);
      if (node_ == list_->head_) {
        node_ = nullptr;
      }
    }
    // Moves to the first key at or after `target`.
    void Seek(const Key& target) { node_ = list_->FindGreaterOrEqual(target, nullptr); }
    void SeekToFirst() { node_ = list_->head_->Next(0); }
    void SeekToLast() {
      node_ = list_->FindLast();
      if (node_ == list_->head_) {
        node_ = nullptr;
      }
    }

   private:
    const SkipList* list_;
    const Node* node_ = nullptr;
  };

 private:
  // Each level holds about a quarter of the nodes of the level below; 12 levels index 4^12 (about
  // 16M) keys at logarithmic cost.
  static constexpr int kMaxHeight = 12;
  static constexpr uint32_t kBranching = 4;

  struct Node {
    Node(const Key& node_key, std::atomic<Node*>* node_links) : key(node_key), links(node_links) {}

    [[nodiscard]] Node* Next(int level) const {
      return links[level].load(std::memory_order_acquire);
    }
    void SetNext(int level, Node* node) { links[level].store(node, std::memory_order_release); }
    // Relaxed access is safe only for links of a node not yet published.
    [[nodiscard]] Node* RelaxedNext(int level) const {
      return links[level].load(std::memory_order_relaxed);
    }
    void RelaxedSetNext(int level, Node* node) {
      links[level].store(node, std::memory_order_relaxed);
    }

    Key key;
    // One link per level, allocated right after the node in the arena.
    std::atomic<Node*>* links;
  };

  Node* NewNode(const Key& key, int height);
  int RandomHeight();
  [[nodiscard]] int Height() const { return max_height_.load(std::memory_order_relaxed); }
  [[nodiscard]] bool KeyIsAfterNode(const Key& key, const Node* node) const {
    return node != nullptr && compare_(node->key, key) < 0;
  }
  Node* FindGreaterOrEqual(const Key& key, std::array<Node*, kMaxHeight>* previous) const;
  const Node* FindLessThan(const Key& key) const;
  const Node* FindLast() const;

  Comparator compare_;
  Arena* arena_;
  Node* head_;
  std::atomic<int> max_height_{1};
  // A small deterministic generator, so test runs and benchmarks are reproducible.
  uint32_t random_state_ = 0xdeadbeef;
};

template <typename Key, class Comparator>
SkipList<Key, Comparator>::SkipList(Comparator compare, Arena* arena)
    : compare_(compare), arena_(arena), head_(NewNode(Key{}, kMaxHeight)) {}

template <typename Key, class Comparator>
typename SkipList<Key, Comparator>::Node* SkipList<Key, Comparator>::NewNode(const Key& key,
                                                                             int height) {
  char* memory = arena_->AllocateAligned(sizeof(Node) + (sizeof(std::atomic<Node*>) * height));
  auto* links = reinterpret_cast<std::atomic<Node*>*>(memory + sizeof(Node));
  for (int level = 0; level < height; ++level) {
    new (&links[level]) std::atomic<Node*>(nullptr);
  }
  return new (memory) Node(key, links);
}

template <typename Key, class Comparator>
int SkipList<Key, Comparator>::RandomHeight() {
  int height = 1;
  while (height < kMaxHeight) {
    // xorshift32
    random_state_ ^= random_state_ << 13;
    random_state_ ^= random_state_ >> 17;
    random_state_ ^= random_state_ << 5;
    if (random_state_ % kBranching != 0) {
      break;
    }
    ++height;
  }
  return height;
}

template <typename Key, class Comparator>
typename SkipList<Key, Comparator>::Node* SkipList<Key, Comparator>::FindGreaterOrEqual(
    const Key& key, std::array<Node*, kMaxHeight>* previous) const {
  Node* node = head_;
  int level = Height() - 1;
  while (true) {
    Node* next = node->Next(level);
    if (KeyIsAfterNode(key, next)) {
      node = next;
      continue;
    }
    if (previous != nullptr) {
      (*previous)[level] = node;
    }
    if (level == 0) {
      return next;
    }
    --level;
  }
}

template <typename Key, class Comparator>
const typename SkipList<Key, Comparator>::Node* SkipList<Key, Comparator>::FindLessThan(
    const Key& key) const {
  const Node* node = head_;
  int level = Height() - 1;
  while (true) {
    const Node* next = node->Next(level);
    if (next != nullptr && compare_(next->key, key) < 0) {
      node = next;
      continue;
    }
    if (level == 0) {
      return node;
    }
    --level;
  }
}

template <typename Key, class Comparator>
const typename SkipList<Key, Comparator>::Node* SkipList<Key, Comparator>::FindLast() const {
  const Node* node = head_;
  int level = Height() - 1;
  while (true) {
    const Node* next = node->Next(level);
    if (next != nullptr) {
      node = next;
      continue;
    }
    if (level == 0) {
      return node;
    }
    --level;
  }
}

template <typename Key, class Comparator>
void SkipList<Key, Comparator>::Insert(const Key& key) {
  std::array<Node*, kMaxHeight> previous{};
  const Node* successor = FindGreaterOrEqual(key, &previous);
  CHECK(successor == nullptr || compare_(successor->key, key) != 0) << "duplicate skiplist key";
  const int height = RandomHeight();
  if (height > Height()) {
    for (int level = Height(); level < height; ++level) {
      previous[level] = head_;
    }
    // Readers that see the new height before the new links find head_ pointing to nullptr at
    // those levels, which simply sends them down a level.
    max_height_.store(height, std::memory_order_relaxed);
  }
  Node* node = NewNode(key, height);
  for (int level = 0; level < height; ++level) {
    node->RelaxedSetNext(level, previous[level]->RelaxedNext(level));
    previous[level]->SetNext(level, node);
  }
}

template <typename Key, class Comparator>
bool SkipList<Key, Comparator>::Contains(const Key& key) const {
  const Node* node = FindGreaterOrEqual(key, nullptr);
  return node != nullptr && compare_(node->key, key) == 0;
}

}  // namespace osprey::store

#endif  // OSPREY_STORE_SKIPLIST_H_
