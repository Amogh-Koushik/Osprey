#ifndef OSPREY_STORE_TABLE_H_
#define OSPREY_STORE_TABLE_H_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "osprey/store/block.h"
#include "osprey/store/block_cache.h"
#include "osprey/store/env.h"
#include "osprey/store/iterator.h"
#include "osprey/store/options.h"
#include "osprey/store/table_format.h"

namespace osprey::store {

// An open SSTable: the index block and filter in memory, data blocks read on demand through the
// block cache. Owns its file; does not own the cache, which may be null. Thread-safe: every method
// is const and the file and cache support concurrent use.
class Table {
 public:
  // DataLoss for a damaged footer, index or filter.
  // `file_number` identifies the table's blocks in the cache.
  [[nodiscard]] static absl::StatusOr<std::unique_ptr<Table>> Open(
      std::unique_ptr<RandomAccessFile> file, uint64_t file_size, BlockCache* cache,
      uint64_t file_number);

  // The iterator must not outlive the table.
  [[nodiscard]] std::unique_ptr<InternalIterator> NewIterator(const ReadOptions& options) const;
  // False only if no key in the table has this user key.
  [[nodiscard]] bool KeyMayMatch(std::string_view user_key) const;
  // From the cache if present; otherwise read, and cached when `fill_cache` is true.
  [[nodiscard]] absl::StatusOr<std::shared_ptr<const Block>> ReadDataBlock(
      const BlockHandle& handle, bool fill_cache) const;

 private:
  Table(std::unique_ptr<RandomAccessFile> file, Block index, std::string filter, BlockCache* cache,
        uint64_t file_number)
      : file_(std::move(file)),
        index_(std::move(index)),
        filter_(std::move(filter)),
        cache_(cache),
        file_number_(file_number) {}

  std::unique_ptr<RandomAccessFile> file_;
  Block index_;
  std::string filter_;
  BlockCache* cache_;
  uint64_t file_number_;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_TABLE_H_
