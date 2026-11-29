#ifndef OSPREY_STORE_DB_ITERATOR_H_
#define OSPREY_STORE_DB_ITERATOR_H_

#include <memory>

#include "absl/status/status.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/iterator.h"
#include "osprey/store/memtable.h"
#include "osprey/store/options.h"
#include "osprey/store/table.h"
#include "osprey/store/version_set.h"

namespace osprey::store {

// Internal-key iterators that keep their source alive, so a flush or compaction that replaces
// the memtable or deletes the table cannot free what the iterator is reading.
[[nodiscard]] std::unique_ptr<InternalIterator> NewMemTableIterator(
    std::shared_ptr<const MemTable> table);
[[nodiscard]] std::unique_ptr<InternalIterator> NewTableIterator(std::shared_ptr<const Table> table,
                                                                 const ReadOptions& options);
// Never valid; ReadStatus returns `status`. Stands in for a table that could not be opened.
[[nodiscard]] std::unique_ptr<InternalIterator> NewErrorIterator(absl::Status status);

// Turns a merged internal-key iterator into the user's view at `snapshot`: one entry per user
// key holding its newest value with a sequence at most `snapshot`, deleted keys left out, and
// user keys returned by Key(). `version` is held so its table files stay live.
[[nodiscard]] std::unique_ptr<InternalIterator> NewDbIterator(
    std::unique_ptr<InternalIterator> internal, SequenceNumber snapshot,
    std::shared_ptr<const Version> version);

}  // namespace osprey::store

#endif  // OSPREY_STORE_DB_ITERATOR_H_
