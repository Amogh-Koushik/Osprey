#ifndef OSPREY_STORE_BLOCK_H_
#define OSPREY_STORE_BLOCK_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/base/coding.h"
#include "osprey/base/varint.h"

namespace osprey::store {

// An immutable block in the BlockBuilder format, owning its bytes. Safe to read from many threads.
class Block {
 public:
  // DataLoss when the restart array does not fit the contents.
  [[nodiscard]] static absl::StatusOr<Block> FromContents(std::string contents);

  [[nodiscard]] size_t Size() const { return contents_.size(); }
  // The entries, without the restart array.
  [[nodiscard]] std::string_view Entries() const {
    return std::string_view(contents_).substr(0, restart_offset_);
  }
  [[nodiscard]] uint32_t NumRestarts() const { return num_restarts_; }
  [[nodiscard]] uint32_t RestartPoint(uint32_t index) const {
    return DecodeFixed32(contents_.data() + restart_offset_ + (index * sizeof(uint32_t)));
  }

 private:
  Block(std::string contents, uint32_t restart_offset, uint32_t num_restarts)
      : contents_(std::move(contents)),
        restart_offset_(restart_offset),
        num_restarts_(num_restarts) {}

  std::string contents_;
  uint32_t restart_offset_;
  uint32_t num_restarts_;
};

// Iterates a Block in key order. Damaged entries end iteration and set ReadStatus to DataLoss; no
// input makes it read outside the block. `Comparator` compares keys like strcmp. One thread.
template <class Comparator>
class BlockIterator {
 public:
  BlockIterator(const Block* block, Comparator compare)
      : block_(block), compare_(compare), entries_(block->Entries()), current_(Invalid()) {}

  [[nodiscard]] bool Valid() const { return current_ < entries_.size(); }
  [[nodiscard]] std::string_view Key() const { return key_; }
  [[nodiscard]] std::string_view Value() const { return value_; }
  [[nodiscard]] const absl::Status& ReadStatus() const { return status_; }

  void Next() { ParseNextEntry(); }
  void Prev();
  void Seek(std::string_view target);
  void SeekToFirst() {
    SeekToRestart(0);
    ParseNextEntry();
  }
  void SeekToLast();

 private:
  [[nodiscard]] uint32_t Invalid() const { return static_cast<uint32_t>(entries_.size()); }
  void Corrupt() {
    status_ = absl::DataLossError("damaged block entry");
    current_ = Invalid();
    next_ = Invalid();
  }
  void SeekToRestart(uint32_t index);
  bool ParseNextEntry();

  const Block* block_;
  Comparator compare_;
  std::string_view entries_;
  // Offset of the current entry, or entries_.size() when not valid.
  uint32_t current_;
  uint32_t next_ = 0;
  uint32_t restart_index_ = 0;
  std::string key_;
  std::string_view value_;
  absl::Status status_;
};

template <class Comparator>
void BlockIterator<Comparator>::SeekToRestart(uint32_t index) {
  key_.clear();
  restart_index_ = index;
  current_ = Invalid();
  next_ = block_->NumRestarts() == 0 ? Invalid() : block_->RestartPoint(index);
  if (next_ > entries_.size()) {
    Corrupt();
  }
}

template <class Comparator>
bool BlockIterator<Comparator>::ParseNextEntry() {
  if (!status_.ok() || next_ >= entries_.size()) {
    current_ = Invalid();
    return false;
  }
  std::string_view input = entries_.substr(next_);
  // The hot loop of every read, so the Status-free decoder: most of these are one byte.
  const std::optional<uint64_t> shared = TryConsumeVarint64(input);
  const std::optional<uint64_t> unshared =
      shared.has_value() ? TryConsumeVarint64(input) : std::nullopt;
  const std::optional<uint64_t> value_size =
      unshared.has_value() ? TryConsumeVarint64(input) : std::nullopt;
  if (!value_size.has_value() || *shared > key_.size() || *unshared > input.size() ||
      *value_size > input.size() - *unshared) {
    Corrupt();
    return false;
  }
  current_ = next_;
  key_.resize(*shared);
  key_.append(input.substr(0, *unshared));
  value_ = input.substr(*unshared, *value_size);
  next_ = static_cast<uint32_t>(value_.data() + value_.size() - entries_.data());
  while (restart_index_ + 1 < block_->NumRestarts() &&
         block_->RestartPoint(restart_index_ + 1) <= current_) {
    ++restart_index_;
  }
  return true;
}

template <class Comparator>
void BlockIterator<Comparator>::Seek(std::string_view target) {
  if (block_->NumRestarts() == 0) {
    current_ = Invalid();
    return;
  }
  // Find the last restart point whose key is below the target, then scan forward from it.
  uint32_t left = 0;
  uint32_t right = block_->NumRestarts() - 1;
  while (left < right) {
    const uint32_t middle = left + ((right - left + 1) / 2);
    SeekToRestart(middle);
    if (!ParseNextEntry()) {
      Corrupt();
      return;
    }
    if (compare_(key_, target) < 0) {
      left = middle;
    } else {
      right = middle - 1;
    }
  }
  SeekToRestart(left);
  while (ParseNextEntry()) {
    if (compare_(key_, target) >= 0) {
      return;
    }
  }
}

template <class Comparator>
void BlockIterator<Comparator>::SeekToLast() {
  if (block_->NumRestarts() == 0) {
    current_ = Invalid();
    return;
  }
  SeekToRestart(block_->NumRestarts() - 1);
  while (ParseNextEntry() && next_ < entries_.size()) {
  }
}

template <class Comparator>
void BlockIterator<Comparator>::Prev() {
  const uint32_t original = current_;
  // Back up to a restart point strictly before the current entry, then scan up to it.
  uint32_t index = restart_index_;
  while (block_->RestartPoint(index) >= original) {
    if (index == 0) {
      current_ = Invalid();
      return;
    }
    --index;
  }
  SeekToRestart(index);
  while (ParseNextEntry() && next_ < original) {
  }
}

}  // namespace osprey::store

#endif  // OSPREY_STORE_BLOCK_H_
