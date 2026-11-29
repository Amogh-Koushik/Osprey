#include "osprey/store/table.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/store/block.h"
#include "osprey/store/block_cache.h"
#include "osprey/store/bloom.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/iterator.h"
#include "osprey/store/options.h"
#include "osprey/store/table_format.h"

namespace osprey::store {
namespace {

using KeyIterator = BlockIterator<InternalKeyComparator>;

// Walks the index block to choose a data block, then walks that block. A read or decode error
// stops iteration with that error rather than skipping to the next block, so damage never hides
// keys silently.
class TableIterator : public InternalIterator {
 public:
  TableIterator(const Table* table, const Block* index, const ReadOptions& options)
      : table_(table), index_(index, InternalKeyComparator{}), options_(options) {}

  [[nodiscard]] bool Valid() const override { return data_.has_value() && data_->Valid(); }
  // Key, Value, Next and Prev require Valid(), which implies a loaded data block.
  [[nodiscard]] std::string_view Key() const override {
    CHECK(data_.has_value());
    return data_->Key();
  }
  [[nodiscard]] std::string_view Value() const override {
    CHECK(data_.has_value());
    return data_->Value();
  }

  [[nodiscard]] absl::Status ReadStatus() const override {
    if (!status_.ok()) {
      return status_;
    }
    if (!index_.ReadStatus().ok()) {
      return index_.ReadStatus();
    }
    return data_.has_value() ? data_->ReadStatus() : absl::OkStatus();
  }

  void Seek(std::string_view target) override {
    index_.Seek(target);
    LoadDataBlock();
    if (data_.has_value()) {
      data_->Seek(target);
    }
    SkipExhaustedBlocksForward();
  }
  void SeekToFirst() override {
    index_.SeekToFirst();
    LoadDataBlock();
    if (data_.has_value()) {
      data_->SeekToFirst();
    }
    SkipExhaustedBlocksForward();
  }
  void SeekToLast() override {
    index_.SeekToLast();
    LoadDataBlock();
    if (data_.has_value()) {
      data_->SeekToLast();
    }
    SkipExhaustedBlocksBackward();
  }
  void Next() override {
    CHECK(data_.has_value());
    data_->Next();
    SkipExhaustedBlocksForward();
  }
  void Prev() override {
    CHECK(data_.has_value());
    data_->Prev();
    SkipExhaustedBlocksBackward();
  }

 private:
  [[nodiscard]] bool DataFailed() const { return data_.has_value() && !data_->ReadStatus().ok(); }

  void ClearData() {
    data_.reset();
    block_.reset();
  }

  void LoadDataBlock() {
    ClearData();
    if (!index_.Valid() || !status_.ok()) {
      return;
    }
    std::string_view encoded = index_.Value();
    const absl::StatusOr<BlockHandle> handle = ConsumeBlockHandle(encoded);
    if (!handle.ok()) {
      status_ = handle.status();
      return;
    }
    absl::StatusOr<std::shared_ptr<const Block>> block =
        table_->ReadDataBlock(*handle, options_.fill_cache);
    if (!block.ok()) {
      status_ = block.status();
      return;
    }
    block_ = *std::move(block);
    data_.emplace(block_.get(), InternalKeyComparator{});
  }

  void SkipExhaustedBlocksForward() {
    while (!Valid() && status_.ok() && !DataFailed() && index_.Valid()) {
      index_.Next();
      LoadDataBlock();
      if (data_.has_value()) {
        data_->SeekToFirst();
      }
    }
  }

  void SkipExhaustedBlocksBackward() {
    while (!Valid() && status_.ok() && !DataFailed() && index_.Valid()) {
      index_.Prev();
      LoadDataBlock();
      if (data_.has_value()) {
        data_->SeekToLast();
      }
    }
  }

  const Table* table_;
  KeyIterator index_;
  ReadOptions options_;
  // Shared with the cache, so eviction cannot free a block this iterator is reading.
  std::shared_ptr<const Block> block_;
  std::optional<KeyIterator> data_;
  absl::Status status_;
};

}  // namespace

absl::StatusOr<std::unique_ptr<Table>> Table::Open(std::unique_ptr<RandomAccessFile> file,
                                                   uint64_t file_size, BlockCache* cache,
                                                   uint64_t file_number) {
  if (file_size < kFooterBytes) {
    return absl::DataLossError("file too short to be a table");
  }
  std::string footer_bytes(kFooterBytes, '\0');
  const absl::StatusOr<std::string_view> read =
      file->Read(file_size - kFooterBytes, kFooterBytes, footer_bytes.data());
  if (!read.ok()) {
    return read.status();
  }
  const absl::StatusOr<Footer> footer = DecodeFooter(*read);
  if (!footer.ok()) {
    return footer.status();
  }
  absl::StatusOr<std::string> index_contents = ReadBlockContents(*file, footer->index);
  if (!index_contents.ok()) {
    return index_contents.status();
  }
  absl::StatusOr<Block> index = Block::FromContents(*std::move(index_contents));
  if (!index.ok()) {
    return index.status();
  }
  absl::StatusOr<std::string> filter = ReadBlockContents(*file, footer->filter);
  if (!filter.ok()) {
    return filter.status();
  }
  return std::unique_ptr<Table>(
      new Table(std::move(file), *std::move(index), *std::move(filter), cache, file_number));
}

std::unique_ptr<InternalIterator> Table::NewIterator(const ReadOptions& options) const {
  return std::make_unique<TableIterator>(this, &index_, options);
}

bool Table::KeyMayMatch(std::string_view user_key) const {
  return BloomFilterMayContain(filter_, user_key);
}

absl::StatusOr<std::shared_ptr<const Block>> Table::ReadDataBlock(const BlockHandle& handle,
                                                                  bool fill_cache) const {
  const BlockCache::Key key{.file = file_number_, .offset = handle.offset};
  if (cache_ != nullptr) {
    if (std::shared_ptr<const Block> cached = cache_->Lookup(key); cached != nullptr) {
      return cached;
    }
  }
  absl::StatusOr<std::string> contents = ReadBlockContents(*file_, handle);
  if (!contents.ok()) {
    return contents.status();
  }
  absl::StatusOr<Block> block = Block::FromContents(*std::move(contents));
  if (!block.ok()) {
    return block.status();
  }
  auto shared = std::make_shared<const Block>(*std::move(block));
  if (cache_ != nullptr && fill_cache) {
    cache_->Insert(key, shared);
  }
  return shared;
}

}  // namespace osprey::store
