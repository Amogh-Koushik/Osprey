#include "osprey/store/table_builder.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/crc/crc32c.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/base/coding.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/options.h"
#include "osprey/store/table_format.h"
#include "zstd.h"

namespace osprey::store {

TableBuilder::TableBuilder(const TableOptions& options, WritableFile* file)
    : options_(options),
      file_(file),
      data_block_(options.restart_interval),
      // Index entries are few and searched by binary search over restarts, so every key restarts.
      index_block_(1),
      filter_(options.bloom_bits_per_key) {}

void TableBuilder::Add(std::string_view internal_key, std::string_view value) {
  if (!status_.ok()) {
    return;
  }
  filter_.AddKey(ExtractUserKey(internal_key));
  data_block_.Add(internal_key, value);
  last_key_.assign(internal_key);
  ++entries_;
  if (data_block_.CurrentSizeEstimate() >= options_.block_bytes) {
    FlushDataBlock();
  }
}

void TableBuilder::FlushDataBlock() {
  if (data_block_.Empty() || !status_.ok()) {
    return;
  }
  const absl::StatusOr<BlockHandle> handle =
      WriteBlock(data_block_.Finish(), options_.compression == CompressionType::kZstd);
  data_block_.Reset();
  if (!handle.ok()) {
    status_ = handle.status();
    return;
  }
  // The block's last key separates it from the next block; every key in it is at most this.
  std::string encoded;
  AppendBlockHandle(*handle, encoded);
  index_block_.Add(last_key_, encoded);
}

absl::StatusOr<BlockHandle> TableBuilder::WriteBlock(std::string_view contents, bool compress) {
  std::string compressed;
  std::string_view stored = contents;
  auto type = CompressionType::kNone;
  if (compress) {
    compressed.resize(ZSTD_compressBound(contents.size()));
    const size_t size = ZSTD_compress(compressed.data(), compressed.size(), contents.data(),
                                      contents.size(), options_.zstd_level);
    // Store raw unless compression saves at least an eighth, so reads of nearly incompressible
    // blocks skip the decompression cost.
    if (ZSTD_isError(size) == 0U && size < contents.size() - (contents.size() / 8)) {
      compressed.resize(size);
      stored = compressed;
      type = CompressionType::kZstd;
    }
  }
  std::string trailer(1, static_cast<char>(type));
  const absl::crc32c_t crc = absl::ExtendCrc32c(absl::ComputeCrc32c(stored), trailer);
  AppendFixed32(static_cast<uint32_t>(crc), trailer);
  if (absl::Status status = file_->Append(stored); !status.ok()) {
    return status;
  }
  if (absl::Status status = file_->Append(trailer); !status.ok()) {
    return status;
  }
  const BlockHandle handle{.offset = offset_, .size = stored.size()};
  offset_ += stored.size() + kBlockTrailerBytes;
  return handle;
}

absl::Status TableBuilder::Finish() {
  FlushDataBlock();
  if (!status_.ok()) {
    return status_;
  }
  const std::string filter = filter_.Finish();
  const absl::StatusOr<BlockHandle> filter_handle = WriteBlock(filter, false);
  if (!filter_handle.ok()) {
    return filter_handle.status();
  }
  const absl::StatusOr<BlockHandle> index_handle = WriteBlock(index_block_.Finish(), false);
  if (!index_handle.ok()) {
    return index_handle.status();
  }
  const std::string footer = EncodeFooter(Footer{.filter = *filter_handle, .index = *index_handle});
  if (absl::Status status = file_->Append(footer); !status.ok()) {
    return status;
  }
  offset_ += footer.size();
  return absl::OkStatus();
}

}  // namespace osprey::store
