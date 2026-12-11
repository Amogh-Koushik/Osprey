#ifndef OSPREY_INDEX_SEGMENT_BUILDER_H_
#define OSPREY_INDEX_SEGMENT_BUILDER_H_

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/index/bm25.h"
#include "osprey/index/postings_buffer.h"
#include "osprey/index/segment_format.h"
#include "osprey/index/segment_writer.h"
#include "osprey/store/env.h"

namespace osprey::index {

struct SegmentBuildOptions {
  std::string segment_id;
  Bm25Params bm25;
  // Statistics of the whole collection; null means this segment is the whole collection.
  const GlobalStatistics* global = nullptr;
};

// Holds a whole segment's documents and postings in memory, then writes it. Doc ids are assigned
// in the order documents are added. Suited to tests and small collections; ShardBuilder spills
// to disk for large ones. Not thread-safe.
class SegmentBuilder {
 public:
  static absl::StatusOr<SegmentBuilder> Create();

  void Add(uint64_t global_key, std::string_view title, std::string_view section,
           std::string_view body);

  [[nodiscard]] uint32_t Documents() const { return static_cast<uint32_t>(global_keys_.size()); }
  [[nodiscard]] GlobalStatistics LocalStatistics(std::string id) const;

  // Writes every file and meta.pb last. `dir` must not exist yet.
  [[nodiscard]] absl::Status Write(store::Env& env, const std::string& dir,
                                   const SegmentBuildOptions& options) const;

 private:
  explicit SegmentBuilder(PostingsBuffer buffer) : buffer_(std::move(buffer)) {}

  PostingsBuffer buffer_;
  std::vector<std::array<uint32_t, kFieldCount>> lengths_;
  std::vector<uint64_t> global_keys_;
  std::vector<std::string> titles_;
  std::vector<std::string> bodies_;
};

}  // namespace osprey::index

#endif  // OSPREY_INDEX_SEGMENT_BUILDER_H_
