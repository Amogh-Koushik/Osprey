#ifndef OSPREY_INDEX_INDEX_BUILDER_H_
#define OSPREY_INDEX_INDEX_BUILDER_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/synchronization/mutex.h"
#include "osprey/index/bm25.h"
#include "osprey/index/shard_builder.h"
#include "osprey/store/env.h"

namespace osprey::index {

inline constexpr std::string_view kIndexManifestFile = "index.pb";

// The shard a passage belongs to. Keys are (page id << 16) | ordinal, and the shard depends only
// on the page id, so all passages of an article share a shard and stay consecutive there, which
// keeps their postings gaps small. XXH3 makes the choice the same in every process.
uint32_t ShardOf(uint64_t global_key, uint32_t shards);

struct IndexBuildOptions {
  std::string index_id;
  uint32_t shards = 4;
  Bm25Params bm25;
  size_t memory_budget_bytes_per_shard = size_t{1} << 30;
  // Documents waiting per shard before Add blocks, so a fast reader cannot outrun the workers.
  size_t queue_documents = 4096;
};

struct ShardReport {
  uint32_t documents = 0;
  size_t runs = 0;
};

struct IndexBuildReport {
  uint64_t documents = 0;
  std::vector<ShardReport> shards;
};

// Builds a sharded index: Add routes each passage to its shard's queue, one worker thread per
// shard analyses and buffers it, and Finish gathers the shards' statistics into the collection's,
// writes every shard's segment in parallel, and writes index.pb last. Add and Finish must be
// called from one thread.
class IndexBuilder {
 public:
  static absl::StatusOr<std::unique_ptr<IndexBuilder>> Create(store::Env& env, std::string dir,
                                                              IndexBuildOptions options);
  IndexBuilder(const IndexBuilder&) = delete;
  IndexBuilder& operator=(const IndexBuilder&) = delete;
  IndexBuilder(IndexBuilder&&) = delete;
  IndexBuilder& operator=(IndexBuilder&&) = delete;
  ~IndexBuilder();

  absl::Status Add(uint64_t global_key, std::string title, std::string section, std::string body);
  absl::StatusOr<IndexBuildReport> Finish();

 private:
  struct Document {
    uint64_t global_key = 0;
    std::string title;
    std::string section;
    std::string body;
  };

  struct Shard {
    std::unique_ptr<ShardBuilder> builder;
    absl::Mutex mutex;
    absl::CondVar changed;
    std::deque<Document> queue ABSL_GUARDED_BY(mutex);
    bool closed ABSL_GUARDED_BY(mutex) = false;
    absl::Status status ABSL_GUARDED_BY(mutex);
    std::thread worker;
  };

  IndexBuilder(store::Env* env, std::string dir, IndexBuildOptions options)
      : env_(env), dir_(std::move(dir)), options_(std::move(options)) {}

  static void RunWorker(Shard* shard);
  void StopWorkers();
  absl::Status WriteSegments(const GlobalStatistics& global);

  store::Env* env_;
  std::string dir_;
  IndexBuildOptions options_;
  std::vector<std::unique_ptr<Shard>> shards_;
  bool finished_ = false;
};

}  // namespace osprey::index

#endif  // OSPREY_INDEX_INDEX_BUILDER_H_
