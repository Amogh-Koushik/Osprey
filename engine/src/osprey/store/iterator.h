#ifndef OSPREY_STORE_ITERATOR_H_
#define OSPREY_STORE_ITERATOR_H_

#include <string_view>

#include "absl/status/status.h"

namespace osprey::store {

// A position in a sorted sequence of internal keys and values. Implemented by the memtable, by
// tables, and by the merging and database iterators that combine them. Key and Value stay valid
// until the next positioning call. One thread at a time.
class InternalIterator {
 public:
  InternalIterator() = default;
  InternalIterator(const InternalIterator&) = delete;
  InternalIterator& operator=(const InternalIterator&) = delete;
  InternalIterator(InternalIterator&&) = delete;
  InternalIterator& operator=(InternalIterator&&) = delete;
  virtual ~InternalIterator() = default;

  [[nodiscard]] virtual bool Valid() const = 0;
  virtual void SeekToFirst() = 0;
  virtual void SeekToLast() = 0;
  // Moves to the first entry at or after `target`.
  virtual void Seek(std::string_view target) = 0;
  virtual void Next() = 0;
  virtual void Prev() = 0;
  [[nodiscard]] virtual std::string_view Key() const = 0;
  [[nodiscard]] virtual std::string_view Value() const = 0;
  // Not ok after a read failure or damaged data; the iterator is then not Valid.
  [[nodiscard]] virtual absl::Status ReadStatus() const = 0;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_ITERATOR_H_
