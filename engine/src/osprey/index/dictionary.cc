#include "osprey/index/dictionary.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "osprey/base/coding.h"
#include "osprey/base/varint.h"

namespace osprey::index {
namespace {

constexpr size_t kTrailerBytes = 8;

absl::Status Damaged(std::string_view what) {
  return absl::DataLossError(std::string("dictionary: ") + std::string(what));
}

bool ConsumeBytes(std::string_view& input, size_t n, std::string_view& out) {
  if (n > input.size()) {
    return false;
  }
  out = input.substr(0, n);
  input.remove_prefix(n);
  return true;
}

}  // namespace

void DictionaryWriter::Add(std::string_view term, const TermInfo& info) {
  DCHECK(terms_ == 0 || term > previous_term_) << "terms must be added in increasing order";
  DCHECK_GE(info.collection_freq, info.doc_freq);
  const bool first = terms_ % kDictionaryBlockTerms == 0;
  size_t shared = 0;
  if (first) {
    AppendLengthPrefixed(term, index_);
    AppendFixed64(dictionary_.size(), index_);
  } else {
    const size_t limit = std::min(term.size(), previous_term_.size());
    while (shared < limit && term[shared] == previous_term_[shared]) {
      ++shared;
    }
  }
  AppendVarint64(shared, dictionary_);
  AppendVarint64(term.size() - shared, dictionary_);
  dictionary_.append(term.substr(shared));
  AppendVarint64(info.doc_freq, dictionary_);
  AppendVarint64(info.global_doc_freq, dictionary_);
  AppendVarint64(info.collection_freq - info.doc_freq, dictionary_);
  if (first) {
    AppendVarint64(info.postings_offset, dictionary_);
    AppendVarint64(info.positions_offset, dictionary_);
  } else {
    DCHECK_EQ(info.postings_offset, previous_info_.postings_offset + previous_info_.postings_bytes);
    DCHECK_EQ(info.positions_offset,
              previous_info_.positions_offset + previous_info_.positions_bytes);
  }
  AppendVarint64(info.postings_bytes, dictionary_);
  AppendVarint64(info.positions_bytes, dictionary_);
  AppendFixed32(std::bit_cast<uint32_t>(info.max_score), dictionary_);
  previous_term_.assign(term);
  previous_info_ = info;
  ++terms_;
}

std::string DictionaryWriter::Index() const {
  std::string index = index_;
  AppendFixed64(terms_, index);
  return index;
}

absl::StatusOr<Dictionary> Dictionary::Open(std::string_view dictionary, std::string_view index) {
  if (index.size() < kTrailerBytes) {
    return Damaged("index shorter than its trailer");
  }
  const uint64_t terms = DecodeFixed64(index.data() + index.size() - kTrailerBytes);
  index.remove_suffix(kTrailerBytes);
  std::vector<std::string> first_terms;
  std::vector<uint64_t> offsets;
  while (!index.empty()) {
    const std::optional<uint64_t> length = TryConsumeVarint64(index);
    std::string_view term;
    std::string_view offset_bytes;
    if (!length || !ConsumeBytes(index, *length, term) || !ConsumeBytes(index, 8, offset_bytes)) {
      return Damaged("truncated index entry");
    }
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): reads 8 bytes, not a C string.
    const uint64_t offset = DecodeFixed64(offset_bytes.data());
    if (offset >= dictionary.size() || (offsets.empty() ? offset != 0 : offset <= offsets.back()) ||
        (!first_terms.empty() && term <= first_terms.back())) {
      return Damaged("index entries out of order or past the dictionary");
    }
    first_terms.emplace_back(term);
    offsets.push_back(offset);
  }
  const uint64_t expected_blocks =
      (terms / kDictionaryBlockTerms) + static_cast<uint64_t>(terms % kDictionaryBlockTerms != 0);
  if (offsets.size() != expected_blocks) {
    return Damaged("term count disagrees with the number of blocks");
  }
  return Dictionary(dictionary, std::move(first_terms), std::move(offsets), terms);
}

std::string_view Dictionary::BlockBytes(size_t block) const {
  const uint64_t end =
      block + 1 < block_offsets_.size() ? block_offsets_[block + 1] : dictionary_.size();
  return dictionary_.substr(block_offsets_[block], end - block_offsets_[block]);
}

size_t Dictionary::BlockTerms(size_t block) const {
  return std::min<uint64_t>(kDictionaryBlockTerms, terms_ - (block * kDictionaryBlockTerms));
}

absl::Status Dictionary::ParseEntry(std::string_view& input, bool first, std::string& term,
                                    TermInfo& info) {
  const std::optional<uint64_t> shared = TryConsumeVarint64(input);
  const std::optional<uint64_t> suffix_length = TryConsumeVarint64(input);
  std::string_view suffix;
  if (!shared || !suffix_length || (first ? *shared != 0 : *shared > term.size()) ||
      !ConsumeBytes(input, *suffix_length, suffix)) {
    return Damaged("damaged term");
  }
  term.resize(*shared);
  term.append(suffix);
  const std::optional<uint64_t> doc_freq = TryConsumeVarint64(input);
  const std::optional<uint64_t> global_doc_freq = TryConsumeVarint64(input);
  const std::optional<uint64_t> extra_freq = TryConsumeVarint64(input);
  std::optional<uint64_t> postings_offset = info.postings_offset + info.postings_bytes;
  std::optional<uint64_t> positions_offset = info.positions_offset + info.positions_bytes;
  if (first) {
    postings_offset = TryConsumeVarint64(input);
    positions_offset = TryConsumeVarint64(input);
  }
  const std::optional<uint64_t> postings_bytes = TryConsumeVarint64(input);
  const std::optional<uint64_t> positions_bytes = TryConsumeVarint64(input);
  std::string_view score;
  if (!doc_freq || !global_doc_freq || !extra_freq || !postings_offset || !positions_offset ||
      !postings_bytes || !positions_bytes || !ConsumeBytes(input, 4, score) ||
      *doc_freq > std::numeric_limits<uint32_t>::max() ||
      *extra_freq > std::numeric_limits<uint64_t>::max() - *doc_freq) {
    return Damaged("damaged term entry");
  }
  info.doc_freq = static_cast<uint32_t>(*doc_freq);
  info.global_doc_freq = *global_doc_freq;
  info.collection_freq = *doc_freq + *extra_freq;
  info.postings_offset = *postings_offset;
  info.postings_bytes = *postings_bytes;
  info.positions_offset = *positions_offset;
  info.positions_bytes = *positions_bytes;
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): reads 4 bytes, not a C string.
  info.max_score = std::bit_cast<float>(DecodeFixed32(score.data()));
  return absl::OkStatus();
}

absl::StatusOr<std::optional<TermInfo>> Dictionary::Find(std::string_view term) const {
  const auto after = std::ranges::upper_bound(block_first_terms_, term, std::less<>{});
  if (after == block_first_terms_.begin()) {
    return std::nullopt;
  }
  const auto block = static_cast<size_t>(after - block_first_terms_.begin() - 1);
  std::string_view input = BlockBytes(block);
  std::string current;
  TermInfo info;
  for (size_t entry = 0; entry < BlockTerms(block); ++entry) {
    if (absl::Status status = ParseEntry(input, entry == 0, current, info); !status.ok()) {
      return status;
    }
    if (entry == 0 && current != block_first_terms_[block]) {
      return Damaged("block's first term disagrees with the index");
    }
    if (current == term) {
      return info;
    }
    if (std::string_view(current) > term) {
      break;
    }
  }
  return std::nullopt;
}

}  // namespace osprey::index
