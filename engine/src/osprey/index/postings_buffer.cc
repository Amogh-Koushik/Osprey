#include "osprey/index/postings_buffer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "osprey/index/segment_format.h"
#include "osprey/text/analyzer.h"

namespace osprey::index {
namespace {

// Positions of consecutive parts of a field are separated by one unused position, so a phrase
// query can never match across the end of a title and the start of a section path.
constexpr uint32_t kPartGap = 2;
// A rough per-term cost of a hash map slot, the key's heap allocation and three empty vectors.
constexpr size_t kTermOverheadBytes = 128;

}  // namespace

absl::StatusOr<PostingsBuffer> PostingsBuffer::Create() {
  absl::StatusOr<text::Analyzer> analyzer = text::Analyzer::Create();
  if (!analyzer.ok()) {
    return analyzer.status();
  }
  return PostingsBuffer(*std::move(analyzer));
}

uint32_t PostingsBuffer::AddField(Field field, uint32_t doc,
                                  std::span<const std::string_view> parts) {
  absl::flat_hash_map<std::string, std::vector<uint32_t>> document_terms;
  uint32_t next = 0;
  uint32_t length = 0;
  for (const std::string_view part : parts) {
    const std::vector<text::Token> tokens = analyzer_.Analyze(part);
    for (const text::Token& token : tokens) {
      document_terms[token.term].push_back(next + token.position);
    }
    if (!tokens.empty()) {
      next += tokens.back().position + kPartGap;
    }
    length += static_cast<uint32_t>(tokens.size());
  }
  for (auto& [term, positions] : document_terms) {
    auto [entry, inserted] = terms_.try_emplace(FieldKey(field, term));
    if (inserted) {
      memory_bytes_ += entry->first.size() + kTermOverheadBytes;
    }
    TermPostingsData& postings = entry->second;
    postings.doc_ids.push_back(doc);
    postings.freqs.push_back(static_cast<uint32_t>(positions.size()));
    postings.positions.insert(postings.positions.end(), positions.begin(), positions.end());
    memory_bytes_ += sizeof(uint32_t) * (2 + positions.size());
  }
  return length;
}

std::array<uint32_t, kFieldCount> PostingsBuffer::Add(uint32_t doc, std::string_view title,
                                                      std::string_view section,
                                                      std::string_view body) {
  const std::array<std::string_view, 3> text_parts = {title, section, body};
  const std::array<std::string_view, 1> title_parts = {title};
  std::array<uint32_t, kFieldCount> lengths{};
  lengths[static_cast<size_t>(Field::kText)] = AddField(Field::kText, doc, text_parts);
  lengths[static_cast<size_t>(Field::kTitle)] = AddField(Field::kTitle, doc, title_parts);
  return lengths;
}

std::vector<const std::pair<const std::string, TermPostingsData>*> PostingsBuffer::Sorted() const {
  std::vector<const std::pair<const std::string, TermPostingsData>*> sorted;
  sorted.reserve(terms_.size());
  for (const auto& entry : terms_) {
    sorted.push_back(&entry);
  }
  std::ranges::sort(sorted, [](const auto* a, const auto* b) { return a->first < b->first; });
  return sorted;
}

void PostingsBuffer::Clear() {
  terms_.clear();
  memory_bytes_ = 0;
}

}  // namespace osprey::index
