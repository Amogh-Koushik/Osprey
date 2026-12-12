#include "osprey/index/index_builder.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "osprey/base/coding.h"
#include "osprey/index/segment_writer.h"
#include "osprey/index/shard_builder.h"
#include "osprey/store/env.h"
#include "osprey/v1/segment.pb.h"
#include "xxhash.h"

namespace osprey::index {
namespace {

std::string ShardName(uint32_t shard) {
  return absl::StrCat("shard-", absl::Dec(shard, absl::kZeroPad4));
}

}  // namespace

uint32_t ShardOf(uint64_t global_key, uint32_t shards) {
  std::string page;
  AppendBigEndian64(global_key >> 16, page);
  return static_cast<uint32_t>(XXH3_64bits(page.data(), page.size()) % shards);
}

absl::StatusOr<std::unique_ptr<IndexBuilder>> IndexBuilder::Create(store::Env& env, std::string dir,
                                                                   IndexBuildOptions options) {
  if (options.shards == 0) {
    return absl::InvalidArgumentError("an index needs at least one shard");
  }
  if (env.FileExists(dir)) {
    return absl::AlreadyExistsError(absl::StrCat("index directory ", dir, " exists"));
  }
  if (absl::Status status = env.CreateDir(dir); !status.ok()) {
    return status;
  }
  std::unique_ptr<IndexBuilder> builder(new IndexBuilder(&env, std::move(dir), std::move(options)));
  for (uint32_t shard = 0; shard < builder->options_.shards; ++shard) {
    absl::StatusOr<std::unique_ptr<ShardBuilder>> shard_builder = ShardBuilder::Create(
        env, absl::StrCat(builder->dir_, "/", ShardName(shard)),
        {.segment_id = absl::StrCat(builder->options_.index_id, "/", ShardName(shard)),
         .bm25 = builder->options_.bm25,
         .memory_budget_bytes = builder->options_.memory_budget_bytes_per_shard});
    if (!shard_builder.ok()) {
      return shard_builder.status();
    }
    auto state = std::make_unique<Shard>();
    state->builder = *std::move(shard_builder);
    builder->shards_.push_back(std::move(state));
  }
  for (const auto& shard : builder->shards_) {
    shard->worker = std::thread(&IndexBuilder::RunWorker, shard.get());
  }
  return builder;
}

IndexBuilder::~IndexBuilder() { StopWorkers(); }

void IndexBuilder::RunWorker(Shard* shard) {
  while (true) {
    Document document;
    {
      const absl::MutexLock lock(shard->mutex);
      while (shard->queue.empty() && !shard->closed) {
        shard->changed.Wait(&shard->mutex);
      }
      if (shard->queue.empty()) {
        break;
      }
      document = std::move(shard->queue.front());
      shard->queue.pop_front();
      shard->changed.SignalAll();
    }
    absl::Status status =
        shard->builder->Add(document.global_key, document.title, document.section, document.body);
    if (!status.ok()) {
      const absl::MutexLock lock(shard->mutex);
      shard->status = std::move(status);
      shard->changed.SignalAll();
      return;
    }
  }
  absl::Status status = shard->builder->FinishDocuments();
  const absl::MutexLock lock(shard->mutex);
  shard->status = std::move(status);
}

absl::Status IndexBuilder::Add(uint64_t global_key, std::string title, std::string section,
                               std::string body) {
  Shard& shard = *shards_[ShardOf(global_key, options_.shards)];
  const absl::MutexLock lock(shard.mutex);
  while (shard.queue.size() >= options_.queue_documents && shard.status.ok()) {
    shard.changed.Wait(&shard.mutex);
  }
  if (!shard.status.ok()) {
    return shard.status;
  }
  shard.queue.push_back({.global_key = global_key,
                         .title = std::move(title),
                         .section = std::move(section),
                         .body = std::move(body)});
  shard.changed.SignalAll();
  return absl::OkStatus();
}

void IndexBuilder::StopWorkers() {
  for (const auto& shard : shards_) {
    const absl::MutexLock lock(shard->mutex);
    shard->closed = true;
    shard->changed.SignalAll();
  }
  for (const auto& shard : shards_) {
    if (shard->worker.joinable()) {
      shard->worker.join();
    }
  }
}

absl::Status IndexBuilder::WriteSegments(const GlobalStatistics& global) {
  std::vector<absl::Status> results(shards_.size());
  std::vector<std::thread> writers;
  writers.reserve(shards_.size());
  for (size_t shard = 0; shard < shards_.size(); ++shard) {
    writers.emplace_back(
        [&, shard] { results[shard] = shards_[shard]->builder->WriteSegment(global); });
  }
  for (std::thread& writer : writers) {
    writer.join();
  }
  for (const absl::Status& status : results) {
    if (!status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<IndexBuildReport> IndexBuilder::Finish() {
  if (finished_) {
    return absl::FailedPreconditionError("Finish was already called");
  }
  finished_ = true;
  StopWorkers();
  std::vector<GlobalStatistics> stats;
  IndexBuildReport report;
  for (const auto& shard : shards_) {
    {
      const absl::MutexLock lock(shard->mutex);
      if (!shard->status.ok()) {
        return shard->status;
      }
    }
    stats.push_back(shard->builder->LocalStatistics(options_.index_id));
    report.shards.push_back(
        {.documents = shard->builder->Documents(), .runs = shard->builder->Runs()});
    report.documents += shard->builder->Documents();
  }
  const GlobalStatistics global = MergeStatistics(options_.index_id, stats);
  stats.clear();
  if (absl::Status status = WriteSegments(global); !status.ok()) {
    return status;
  }
  v1::IndexManifest manifest;
  manifest.set_index_id(options_.index_id);
  manifest.set_document_count(report.documents);
  for (uint32_t shard = 0; shard < options_.shards; ++shard) {
    manifest.add_shards(ShardName(shard));
  }
  absl::StatusOr<std::unique_ptr<store::WritableFile>> file =
      env_->NewWritableFile(absl::StrCat(dir_, "/", kIndexManifestFile));
  if (!file.ok()) {
    return file.status();
  }
  if (absl::Status status = (*file)->Append(manifest.SerializeAsString()); !status.ok()) {
    return status;
  }
  if (absl::Status status = (*file)->Sync(); !status.ok()) {
    return status;
  }
  if (absl::Status status = (*file)->Close(); !status.ok()) {
    return status;
  }
  if (absl::Status status = env_->SyncDir(dir_); !status.ok()) {
    return status;
  }
  return report;
}

}  // namespace osprey::index
