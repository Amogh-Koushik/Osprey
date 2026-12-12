#ifndef OSPREY_INDEX_SHARD_BUILDER_H_
#define OSPREY_INDEX_SHARD_BUILDER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/index/bm25.h"
#include "osprey/index/postings_buffer.h"
#include "osprey/index/segment_writer.h"
#include "osprey/store/env.h"

namespace osprey::index {

struct ShardBuildOptions {
  std::string segment_id;
  Bm25Params bm25;
  // Buffered postings are written to a run file when their estimated size passes this.
  size_t memory_budget_bytes = size_t{1} << 30;
};

// Builds one shard's segment with single-pass in-memory indexing: postings are buffered until
// the memory budget, then spilled to a sorted run file; stored text and lengths go straight to
// the segment. After FinishDocuments, the shard's statistics feed the collection's; WriteSegment
// merges the runs with those statistics and removes them. Not thread-safe; one per thread.
class ShardBuilder {
 public:
  static absl::StatusOr<std::unique_ptr<ShardBuilder>> Create(store::Env& env, std::string dir,
                                                              ShardBuildOptions options);

  absl::Status Add(uint64_t global_key, std::string_view title, std::string_view section,
                   std::string_view body);
  absl::Status FinishDocuments();
  [[nodiscard]] GlobalStatistics LocalStatistics(std::string id) const;
  absl::Status WriteSegment(const GlobalStatistics& global);

  [[nodiscard]] size_t Runs() const { return runs_; }
  [[nodiscard]] uint32_t Documents() const { return writer_->Documents(); }

 private:
  ShardBuilder(store::Env* env, std::string dir, ShardBuildOptions options, PostingsBuffer buffer,
               std::unique_ptr<SegmentWriter> writer)
      : env_(env),
        dir_(std::move(dir)),
        options_(std::move(options)),
        buffer_(std::move(buffer)),
        writer_(std::move(writer)) {}

  [[nodiscard]] std::string RunPath(size_t run) const;
  absl::Status SpillRun();
  absl::Status MergeRuns();

  store::Env* env_;
  std::string dir_;
  ShardBuildOptions options_;
  PostingsBuffer buffer_;
  std::unique_ptr<SegmentWriter> writer_;
  absl::flat_hash_map<std::string, uint64_t> doc_freqs_;
  size_t runs_ = 0;
};

}  // namespace osprey::index

#endif  // OSPREY_INDEX_SHARD_BUILDER_H_
