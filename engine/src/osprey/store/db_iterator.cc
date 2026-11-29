#include "osprey/store/db_iterator.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/iterator.h"
#include "osprey/store/memtable.h"
#include "osprey/store/options.h"
#include "osprey/store/table.h"
#include "osprey/store/version_set.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

class MemTableIterator : public InternalIterator {
 public:
  explicit MemTableIterator(std::shared_ptr<const MemTable> table)
      : table_(std::move(table)), it_(table_.get()) {}

  [[nodiscard]] bool Valid() const override { return it_.Valid(); }
  void SeekToFirst() override { it_.SeekToFirst(); }
  void SeekToLast() override { it_.SeekToLast(); }
  void Seek(std::string_view target) override { it_.Seek(target); }
  void Next() override { it_.Next(); }
  void Prev() override { it_.Prev(); }
  [[nodiscard]] std::string_view Key() const override { return it_.InternalKey(); }
  [[nodiscard]] std::string_view Value() const override { return it_.Value(); }
  [[nodiscard]] absl::Status ReadStatus() const override { return absl::OkStatus(); }

 private:
  std::shared_ptr<const MemTable> table_;
  MemTable::Iterator it_;
};

class OwningTableIterator : public InternalIterator {
 public:
  OwningTableIterator(std::shared_ptr<const Table> table, const ReadOptions& options)
      : table_(std::move(table)), it_(table_->NewIterator(options)) {}

  [[nodiscard]] bool Valid() const override { return it_->Valid(); }
  void SeekToFirst() override { it_->SeekToFirst(); }
  void SeekToLast() override { it_->SeekToLast(); }
  void Seek(std::string_view target) override { it_->Seek(target); }
  void Next() override { it_->Next(); }
  void Prev() override { it_->Prev(); }
  [[nodiscard]] std::string_view Key() const override { return it_->Key(); }
  [[nodiscard]] std::string_view Value() const override { return it_->Value(); }
  [[nodiscard]] absl::Status ReadStatus() const override { return it_->ReadStatus(); }

 private:
  // Declared first so the table outlives the iterator reading it.
  std::shared_ptr<const Table> table_;
  std::unique_ptr<InternalIterator> it_;
};

class ErrorIterator : public InternalIterator {
 public:
  explicit ErrorIterator(absl::Status status) : status_(std::move(status)) {}

  [[nodiscard]] bool Valid() const override { return false; }
  void SeekToFirst() override {}
  void SeekToLast() override {}
  void Seek(std::string_view /*target*/) override {}
  void Next() override {}
  void Prev() override {}
  [[nodiscard]] std::string_view Key() const override { return {}; }
  [[nodiscard]] std::string_view Value() const override { return {}; }
  [[nodiscard]] absl::Status ReadStatus() const override { return status_; }

 private:
  absl::Status status_;
};

// Moving forward, the internal iterator sits on the entry being returned. Moving backward, it
// sits just before every entry of the current user key, and the key and value are copied into
// saved_key_ and saved_value_, because finding the newest visible version of a key while moving
// backward means reading past it. This is LevelDB's DBIter scheme.
class DbIterator : public InternalIterator {
 public:
  DbIterator(std::unique_ptr<InternalIterator> internal, SequenceNumber snapshot,
             std::shared_ptr<const Version> version)
      : version_(std::move(version)), internal_(std::move(internal)), snapshot_(snapshot) {}

  [[nodiscard]] bool Valid() const override { return valid_; }

  void SeekToFirst() override {
    direction_ = Direction::kForward;
    saved_value_.clear();
    internal_->SeekToFirst();
    FindNextUserEntry(/*skipping=*/false);
  }

  void SeekToLast() override {
    direction_ = Direction::kBackward;
    saved_value_.clear();
    internal_->SeekToLast();
    FindPrevUserEntry();
  }

  void Seek(std::string_view target) override {
    direction_ = Direction::kForward;
    saved_value_.clear();
    saved_key_.clear();
    // The value tag sorts first among entries with this sequence, so the seek lands on the newest
    // version visible at the snapshot.
    AppendInternalKey(target, snapshot_, ValueType::kValue, saved_key_);
    internal_->Seek(saved_key_);
    FindNextUserEntry(/*skipping=*/false);
  }

  void Next() override {
    if (direction_ == Direction::kBackward) {
      // The internal iterator is just before the current key's entries (or exhausted, if the
      // current key is the first); stepping forward reaches them, and skipping passes them.
      direction_ = Direction::kForward;
      if (internal_->Valid()) {
        internal_->Next();
      } else {
        internal_->SeekToFirst();
      }
    } else {
      saved_key_.assign(ExtractUserKey(internal_->Key()));
      internal_->Next();
    }
    FindNextUserEntry(/*skipping=*/true);
  }

  void Prev() override {
    if (direction_ == Direction::kForward) {
      // Back up to the last entry of an earlier user key.
      saved_key_.assign(ExtractUserKey(internal_->Key()));
      internal_->Prev();
      while (internal_->Valid() && ExtractUserKey(internal_->Key()) >= saved_key_) {
        internal_->Prev();
      }
      direction_ = Direction::kBackward;
    }
    FindPrevUserEntry();
  }

  [[nodiscard]] std::string_view Key() const override {
    return direction_ == Direction::kForward ? ExtractUserKey(internal_->Key())
                                             : std::string_view(saved_key_);
  }

  [[nodiscard]] std::string_view Value() const override {
    return direction_ == Direction::kForward ? internal_->Value() : std::string_view(saved_value_);
  }

  [[nodiscard]] absl::Status ReadStatus() const override {
    return status_.ok() ? internal_->ReadStatus() : status_;
  }

 private:
  enum class Direction : uint8_t { kForward, kBackward };

  // The current internal entry if it is visible at the snapshot; stops the iterator on a
  // damaged key.
  std::optional<ParsedInternalKey> VisibleEntry() {
    absl::StatusOr<ParsedInternalKey> parsed = ParseInternalKey(internal_->Key());
    if (!parsed.ok()) {
      status_ = parsed.status();
      return std::nullopt;
    }
    if (parsed->sequence > snapshot_) {
      return std::nullopt;
    }
    return *parsed;
  }

  // Moves forward to the first visible value whose user key is not hidden. With `skipping`,
  // every entry with a user key at or before saved_key_ is hidden.
  void FindNextUserEntry(bool skipping) {
    for (; internal_->Valid() && status_.ok(); internal_->Next()) {
      const std::optional<ParsedInternalKey> entry = VisibleEntry();
      if (!entry.has_value()) {
        continue;
      }
      if (skipping && entry->user_key <= saved_key_) {
        continue;
      }
      if (entry->type == ValueType::kDeletion) {
        // Hides the older versions of this key that follow.
        saved_key_.assign(entry->user_key);
        skipping = true;
        continue;
      }
      valid_ = true;
      return;
    }
    valid_ = false;
  }

  // Moves backward over every entry of the previous user key, keeping its newest visible
  // version, and stops just before that key's oldest entry.
  void FindPrevUserEntry() {
    std::optional<ValueType> newest_type;
    for (; internal_->Valid() && status_.ok(); internal_->Prev()) {
      const std::optional<ParsedInternalKey> entry = VisibleEntry();
      if (!entry.has_value()) {
        continue;
      }
      if (newest_type == ValueType::kValue && entry->user_key < saved_key_) {
        // An entry of an earlier key: the saved value is the answer.
        break;
      }
      // Moving backward, each later entry of the same key is newer and replaces the earlier one.
      newest_type = entry->type;
      if (entry->type == ValueType::kDeletion) {
        saved_key_.clear();
        saved_value_.clear();
      } else {
        saved_key_.assign(entry->user_key);
        saved_value_.assign(internal_->Value());
      }
    }
    if (newest_type == ValueType::kValue && status_.ok()) {
      valid_ = true;
      return;
    }
    valid_ = false;
    saved_key_.clear();
    saved_value_.clear();
  }

  // Declared first so the version outlives the iterators over its tables.
  std::shared_ptr<const Version> version_;
  std::unique_ptr<InternalIterator> internal_;
  SequenceNumber snapshot_;
  Direction direction_ = Direction::kForward;
  bool valid_ = false;
  std::string saved_key_;
  std::string saved_value_;
  absl::Status status_;
};

}  // namespace

std::unique_ptr<InternalIterator> NewMemTableIterator(std::shared_ptr<const MemTable> table) {
  return std::make_unique<MemTableIterator>(std::move(table));
}

std::unique_ptr<InternalIterator> NewTableIterator(std::shared_ptr<const Table> table,
                                                   const ReadOptions& options) {
  return std::make_unique<OwningTableIterator>(std::move(table), options);
}

std::unique_ptr<InternalIterator> NewErrorIterator(absl::Status status) {
  return std::make_unique<ErrorIterator>(std::move(status));
}

std::unique_ptr<InternalIterator> NewDbIterator(std::unique_ptr<InternalIterator> internal,
                                                SequenceNumber snapshot,
                                                std::shared_ptr<const Version> version) {
  return std::make_unique<DbIterator>(std::move(internal), snapshot, std::move(version));
}

}  // namespace osprey::store
