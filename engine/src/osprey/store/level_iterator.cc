#include "osprey/store/level_iterator.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/store/db_iterator.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/iterator.h"
#include "osprey/store/options.h"
#include "osprey/store/table.h"
#include "osprey/store/version_edit.h"

namespace osprey::store {
namespace {

class LevelIterator : public InternalIterator {
 public:
  LevelIterator(std::vector<FileMetaData> files, const ReadOptions& options, TableOpener open)
      : files_(std::move(files)), options_(options), open_(std::move(open)) {}

  [[nodiscard]] bool Valid() const override { return table_ != nullptr && table_->Valid(); }

  void SeekToFirst() override {
    OpenFile(0);
    if (table_ != nullptr) {
      table_->SeekToFirst();
    }
    SkipEmptyForward();
  }

  void SeekToLast() override {
    OpenFile(files_.empty() ? 0 : files_.size() - 1);
    if (table_ != nullptr) {
      table_->SeekToLast();
    }
    SkipEmptyBackward();
  }

  void Seek(std::string_view target) override {
    // The first table whose largest key is at or after the target is the only one that can
    // hold the first entry at or after it.
    const auto file = std::ranges::partition_point(files_, [target](const FileMetaData& f) {
      return InternalKeyComparator{}(f.largest, target) < 0;
    });
    OpenFile(static_cast<size_t>(file - files_.begin()));
    if (table_ != nullptr) {
      table_->Seek(target);
    }
    SkipEmptyForward();
  }

  void Next() override {
    table_->Next();
    SkipEmptyForward();
  }

  void Prev() override {
    table_->Prev();
    SkipEmptyBackward();
  }

  [[nodiscard]] std::string_view Key() const override { return table_->Key(); }
  [[nodiscard]] std::string_view Value() const override { return table_->Value(); }

  [[nodiscard]] absl::Status ReadStatus() const override {
    if (!status_.ok()) {
      return status_;
    }
    return table_ != nullptr ? table_->ReadStatus() : absl::OkStatus();
  }

 private:
  // Positions on file `index`, or on nothing when `index` is past the end or the open fails.
  void OpenFile(size_t index) {
    if (index == index_ && table_ != nullptr) {
      return;
    }
    table_.reset();
    index_ = index;
    if (index >= files_.size() || !status_.ok()) {
      return;
    }
    absl::StatusOr<std::shared_ptr<const Table>> table = open_(files_[index]);
    if (!table.ok()) {
      status_ = table.status();
      return;
    }
    table_ = NewTableIterator(*std::move(table), options_);
  }

  // Moves to the start of the following tables while the current one has run out.
  void SkipEmptyForward() {
    while (table_ != nullptr && !table_->Valid() && table_->ReadStatus().ok() &&
           index_ + 1 < files_.size()) {
      OpenFile(index_ + 1);
      if (table_ != nullptr) {
        table_->SeekToFirst();
      }
    }
  }

  void SkipEmptyBackward() {
    while (table_ != nullptr && !table_->Valid() && table_->ReadStatus().ok() && index_ > 0) {
      OpenFile(index_ - 1);
      if (table_ != nullptr) {
        table_->SeekToLast();
      }
    }
  }

  std::vector<FileMetaData> files_;
  ReadOptions options_;
  TableOpener open_;
  size_t index_ = 0;
  std::unique_ptr<InternalIterator> table_;
  absl::Status status_;
};

}  // namespace

std::unique_ptr<InternalIterator> NewLevelIterator(std::vector<FileMetaData> files,
                                                   const ReadOptions& options, TableOpener open) {
  return std::make_unique<LevelIterator>(std::move(files), options, std::move(open));
}

}  // namespace osprey::store
