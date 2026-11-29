#ifndef OSPREY_STORE_TABLE_BUILDER_H_
#define OSPREY_STORE_TABLE_BUILDER_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/store/block_builder.h"
#include "osprey/store/bloom.h"
#include "osprey/store/env.h"
#include "osprey/store/options.h"
#include "osprey/store/table_format.h"

namespace osprey::store {

// Writes an SSTable from internal keys added in increasing order. The filter covers user keys;
// the index maps each data block's last key to its handle. Does not own `file`, and does not sync
// or close it. One thread.
class TableBuilder {
 public:
  TableBuilder(const TableOptions& options, WritableFile* file);

  void Add(std::string_view internal_key, std::string_view value);
  // Writes the last data block, the filter, the index and the footer.
  [[nodiscard]] absl::Status Finish();

  [[nodiscard]] uint64_t FileSize() const { return offset_; }
  [[nodiscard]] uint64_t NumEntries() const { return entries_; }

 private:
  void FlushDataBlock();
  absl::StatusOr<BlockHandle> WriteBlock(std::string_view contents, bool compress);

  TableOptions options_;
  WritableFile* file_;
  BlockBuilder data_block_;
  BlockBuilder index_block_;
  BloomFilterBuilder filter_;
  std::string last_key_;
  uint64_t offset_ = 0;
  uint64_t entries_ = 0;
  // The first write error; later calls do nothing and Finish reports it.
  absl::Status status_;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_TABLE_BUILDER_H_
