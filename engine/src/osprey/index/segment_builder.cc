#include "osprey/index/segment_builder.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/index/postings_buffer.h"
#include "osprey/index/segment_format.h"
#include "osprey/index/segment_writer.h"
#include "osprey/store/env.h"

namespace osprey::index {

absl::StatusOr<SegmentBuilder> SegmentBuilder::Create() {
  absl::StatusOr<PostingsBuffer> buffer = PostingsBuffer::Create();
  if (!buffer.ok()) {
    return buffer.status();
  }
  return SegmentBuilder(*std::move(buffer));
}

void SegmentBuilder::Add(uint64_t global_key, std::string_view title, std::string_view section,
                         std::string_view body) {
  lengths_.push_back(buffer_.Add(Documents(), title, section, body));
  global_keys_.push_back(global_key);
  titles_.emplace_back(title);
  bodies_.emplace_back(body);
}

GlobalStatistics SegmentBuilder::LocalStatistics(std::string id) const {
  GlobalStatistics stats{
      .id = std::move(id), .documents = Documents(), .total_lengths = {}, .doc_freqs = {}};
  for (const auto& lengths : lengths_) {
    for (size_t field = 0; field < kFieldCount; ++field) {
      stats.total_lengths[field] += lengths[field];
    }
  }
  stats.doc_freqs.reserve(buffer_.Terms().size());
  for (const auto& [key, postings] : buffer_.Terms()) {
    stats.doc_freqs.emplace(key, postings.doc_ids.size());
  }
  return stats;
}

absl::Status SegmentBuilder::Write(store::Env& env, const std::string& dir,
                                   const SegmentBuildOptions& options) const {
  absl::StatusOr<std::unique_ptr<SegmentWriter>> writer =
      SegmentWriter::Create(env, dir, options.segment_id, options.bm25);
  if (!writer.ok()) {
    return writer.status();
  }
  for (uint32_t doc = 0; doc < Documents(); ++doc) {
    if (absl::Status status =
            (*writer)->AddDocument(global_keys_[doc], lengths_[doc], titles_[doc], bodies_[doc]);
        !status.ok()) {
      return status;
    }
  }
  const GlobalStatistics local =
      options.global == nullptr ? LocalStatistics(options.segment_id) : GlobalStatistics{};
  (*writer)->BeginTerms(options.global == nullptr ? local : *options.global);
  for (const auto* entry : buffer_.Sorted()) {
    const TermPostingsData& postings = entry->second;
    if (absl::Status status =
            (*writer)->AddTerm(entry->first, postings.doc_ids, postings.freqs, postings.positions);
        !status.ok()) {
      return status;
    }
  }
  return (*writer)->Finish();
}

}  // namespace osprey::index
