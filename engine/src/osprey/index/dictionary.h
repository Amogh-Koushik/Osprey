#ifndef OSPREY_INDEX_DICTIONARY_H_
#define OSPREY_INDEX_DICTIONARY_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace osprey::index {

inline constexpr size_t kDictionaryBlockTerms = 32;

// A term's entry. `doc_freq` counts documents in this segment; `global_doc_freq` counts them in
// the whole collection, from the global statistics the segment was built with, and is what IDF
// uses, so every shard scores a term the same way.
struct TermInfo {
  uint32_t doc_freq = 0;
  uint64_t global_doc_freq = 0;
  uint64_t collection_freq = 0;
  uint64_t postings_offset = 0;
  uint64_t postings_bytes = 0;
  uint64_t positions_offset = 0;
  uint64_t positions_bytes = 0;
  float max_score = 0;

  friend bool operator==(const TermInfo&, const TermInfo&) = default;
};

// Builds the two dictionary files from terms added in strictly increasing bytewise order, whose
// postings and positions lie end to end in the order of their terms. `dictionary` holds blocks
// of kDictionaryBlockTerms entries; each entry is
//   varint shared prefix length, varint suffix length, suffix bytes,
//   varint df, varint global df, varint collection frequency minus df,
//   first entry of a block only: varint postings offset, varint positions offset,
//   varint postings bytes, varint positions bytes, fixed32 maximum score (IEEE 754)
// The first entry of a block shares no prefix; later entries' offsets follow from the previous
// entry's offset and length. `index` holds, per block, the length-prefixed first term and the
// block's fixed64 offset in `dictionary`, then a fixed64 count of all terms, from which every
// block's entry count follows.
class DictionaryWriter {
 public:
  void Add(std::string_view term, const TermInfo& info);

  [[nodiscard]] const std::string& Dictionary() const { return dictionary_; }
  [[nodiscard]] std::string Index() const;
  [[nodiscard]] size_t Terms() const { return terms_; }

 private:
  std::string dictionary_;
  std::string index_;
  std::string previous_term_;
  TermInfo previous_info_;
  size_t terms_ = 0;
};

// Reads a dictionary written by DictionaryWriter. Keeps the block-first terms in memory and
// borrows `dictionary`, which must outlive it. Damage found while parsing is DataLoss.
// Immutable and thread-safe after Open.
class Dictionary {
 public:
  static absl::StatusOr<Dictionary> Open(std::string_view dictionary, std::string_view index);

  // The term's entry, nullopt if absent, or DataLoss if its block is damaged.
  [[nodiscard]] absl::StatusOr<std::optional<TermInfo>> Find(std::string_view term) const;

  [[nodiscard]] size_t Blocks() const { return block_first_terms_.size(); }

  // Visits every term in order. `visit` returns false to stop early.
  template <typename Visitor>
  absl::Status ForEach(Visitor visit) const {
    std::string term;
    TermInfo info;
    for (size_t block = 0; block < Blocks(); ++block) {
      std::string_view input = BlockBytes(block);
      for (size_t entry = 0; entry < BlockTerms(block); ++entry) {
        if (absl::Status status = ParseEntry(input, entry == 0, term, info); !status.ok()) {
          return status;
        }
        if (!visit(std::string_view(term), info)) {
          return absl::OkStatus();
        }
      }
    }
    return absl::OkStatus();
  }

 private:
  Dictionary(std::string_view dictionary, std::vector<std::string> first_terms,
             std::vector<uint64_t> offsets, uint64_t terms)
      : dictionary_(dictionary),
        block_first_terms_(std::move(first_terms)),
        block_offsets_(std::move(offsets)),
        terms_(terms) {}

  [[nodiscard]] std::string_view BlockBytes(size_t block) const;
  [[nodiscard]] size_t BlockTerms(size_t block) const;
  static absl::Status ParseEntry(std::string_view& input, bool first, std::string& term,
                                 TermInfo& info);

  std::string_view dictionary_;
  std::vector<std::string> block_first_terms_;
  std::vector<uint64_t> block_offsets_;
  uint64_t terms_;
};

}  // namespace osprey::index

#endif  // OSPREY_INDEX_DICTIONARY_H_
