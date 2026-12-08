#ifndef OSPREY_STORE_LEVEL_ITERATOR_H_
#define OSPREY_STORE_LEVEL_ITERATOR_H_

#include <functional>
#include <memory>
#include <vector>

#include "absl/status/statusor.h"
#include "osprey/store/iterator.h"
#include "osprey/store/options.h"
#include "osprey/store/table.h"
#include "osprey/store/version_edit.h"

namespace osprey::store {

using TableOpener =
    std::function<absl::StatusOr<std::shared_ptr<const Table>>(const FileMetaData& file)>;

// Iterates one level above level 0, whose tables are sorted and do not overlap, as one sorted
// sequence. A seek binary-searches the tables' ranges and opens only the table that can hold the
// target, so it costs one table and one data block instead of one per table, and a table is
// opened only when iteration reaches it.
[[nodiscard]] std::unique_ptr<InternalIterator> NewLevelIterator(std::vector<FileMetaData> files,
                                                                 const ReadOptions& options,
                                                                 TableOpener open);

}  // namespace osprey::store

#endif  // OSPREY_STORE_LEVEL_ITERATOR_H_
