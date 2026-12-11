#ifndef OSPREY_INDEX_POSTINGS_BUFFER_H_
#define OSPREY_INDEX_POSTINGS_BUFFER_H_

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

// One term's postings for consecutive documents: doc ids ascending, and freqs[i] positions for
// document i, concatenated.
struct TermPostingsData {
  std::vector<uint32_t> doc_ids;
  std::vector<uint32_t> freqs;
  std::vector<uint32_t> positions;
};

// Analyses documents into in-memory postings keyed by FieldKey, and estimates the memory they
// take so a builder can spill them before a budget is exceeded. Not thread-safe.
class PostingsBuffer {
 public:
  static absl::StatusOr<PostingsBuffer> Create();

  // Indexes the text field (title, section path and body with a position gap between parts so
  // a phrase cannot span two of them) and the title field, and returns each field's length.
  std::array<uint32_t, kFieldCount> Add(uint32_t doc, std::string_view title,
                                        std::string_view section, std::string_view body);

  [[nodiscard]] size_t MemoryBytes() const { return memory_bytes_; }
  [[nodiscard]] bool Empty() const { return terms_.empty(); }
  [[nodiscard]] const absl::flat_hash_map<std::string, TermPostingsData>& Terms() const {
    return terms_;
  }
  // Entries in bytewise key order, the order segments and runs need.
  [[nodiscard]] std::vector<const std::pair<const std::string, TermPostingsData>*> Sorted() const;
  void Clear();

 private:
  explicit PostingsBuffer(text::Analyzer analyzer) : analyzer_(std::move(analyzer)) {}

  uint32_t AddField(Field field, uint32_t doc, std::span<const std::string_view> parts);

  text::Analyzer analyzer_;
  absl::flat_hash_map<std::string, TermPostingsData> terms_;
  size_t memory_bytes_ = 0;
};

}  // namespace osprey::index

#endif  // OSPREY_INDEX_POSTINGS_BUFFER_H_
