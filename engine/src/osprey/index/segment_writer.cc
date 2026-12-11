#include "osprey/index/segment_writer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/crc/crc32c.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "osprey/base/coding.h"
#include "osprey/index/bitpack.h"
#include "osprey/index/bm25.h"
#include "osprey/index/postings.h"
#include "osprey/index/segment_format.h"
#include "osprey/store/env.h"
#include "osprey/text/analyzer.h"
#include "osprey/v1/segment.pb.h"

namespace osprey::index {
namespace {

constexpr size_t kFlushBytes = 1 << 20;

}  // namespace

GlobalStatistics MergeStatistics(std::string id, std::span<const GlobalStatistics> shards) {
  GlobalStatistics merged{
      .id = std::move(id), .documents = 0, .total_lengths = {}, .doc_freqs = {}};
  for (const GlobalStatistics& shard : shards) {
    merged.documents += shard.documents;
    for (size_t field = 0; field < kFieldCount; ++field) {
      merged.total_lengths[field] += shard.total_lengths[field];
    }
    for (const auto& [key, doc_freq] : shard.doc_freqs) {
      merged.doc_freqs[key] += doc_freq;
    }
  }
  return merged;
}

absl::StatusOr<SegmentFile> SegmentFile::Create(store::Env& env, const std::string& dir,
                                                std::string_view name) {
  absl::StatusOr<std::unique_ptr<store::WritableFile>> file =
      env.NewWritableFile(absl::StrCat(dir, "/", name));
  if (!file.ok()) {
    return file.status();
  }
  return SegmentFile(*std::move(file), name);
}

absl::Status SegmentFile::Append(std::string_view bytes) {
  buffer_.append(bytes);
  size_ += bytes.size();
  crc_ = static_cast<uint32_t>(absl::ExtendCrc32c(absl::crc32c_t{crc_}, bytes));
  return buffer_.size() >= kFlushBytes ? Flush() : absl::OkStatus();
}

absl::Status SegmentFile::Flush() {
  absl::Status status = file_->Append(buffer_);
  buffer_.clear();
  return status;
}

absl::Status SegmentFile::Finish(v1::SegmentMeta& meta) {
  if (absl::Status status = Flush(); !status.ok()) {
    return status;
  }
  if (absl::Status status = file_->Sync(); !status.ok()) {
    return status;
  }
  if (absl::Status status = file_->Close(); !status.ok()) {
    return status;
  }
  v1::SegmentFile* entry = meta.add_files();
  entry->set_name(name_);
  entry->set_size(size_);
  entry->set_crc32c(crc_);
  return absl::OkStatus();
}

absl::StatusOr<std::unique_ptr<SegmentWriter>> SegmentWriter::Create(store::Env& env,
                                                                     std::string dir,
                                                                     std::string segment_id,
                                                                     Bm25Params bm25) {
  if (env.FileExists(dir)) {
    return absl::AlreadyExistsError(absl::StrCat("segment directory ", dir, " exists"));
  }
  if (absl::Status status = env.CreateDir(dir); !status.ok()) {
    return status;
  }
  absl::StatusOr<SegmentFile> stored = SegmentFile::Create(env, dir, kStoredFile);
  absl::StatusOr<SegmentFile> postings = SegmentFile::Create(env, dir, kPostingsFile);
  absl::StatusOr<SegmentFile> positions = SegmentFile::Create(env, dir, kPositionsFile);
  for (const auto* file : {&stored, &postings, &positions}) {
    if (!file->ok()) {
      return file->status();
    }
  }
  return std::unique_ptr<SegmentWriter>(
      new SegmentWriter(&env, std::move(dir), std::move(segment_id), bm25, *std::move(stored),
                        *std::move(postings), *std::move(positions)));
}

absl::Status SegmentWriter::AddDocument(uint64_t global_key,
                                        const std::array<uint32_t, kFieldCount>& lengths,
                                        std::string_view title, std::string_view body) {
  DCHECK(global_ == nullptr) << "documents must all come before terms";
  for (size_t field = 0; field < kFieldCount; ++field) {
    norms_[field].push_back(EncodeNorm(lengths[field]));
    total_lengths_[field] += lengths[field];
  }
  global_keys_.push_back(global_key);
  stored_.Add(title, body);
  return stored_file_.Append(stored_.TakeBytes());
}

void SegmentWriter::BeginTerms(const GlobalStatistics& global) {
  global_ = &global;
  for (size_t field = 0; field < kFieldCount; ++field) {
    const double documents = static_cast<double>(std::max<uint64_t>(global.documents, 1));
    const double average =
        std::max(1.0, static_cast<double>(global.total_lengths[field]) / documents);
    scorers_.emplace_back(bm25_, global.documents, average);
  }
}

absl::Status SegmentWriter::AddTerm(std::string_view key, std::span<const uint32_t> doc_ids,
                                    std::span<const uint32_t> freqs,
                                    std::span<const uint32_t> positions) {
  DCHECK(global_ != nullptr) << "BeginTerms must come first";
  const auto field = static_cast<size_t>(static_cast<uint8_t>(key[0]));
  const auto global = global_->doc_freqs.find(key);
  CHECK(global != global_->doc_freqs.end()) << "global statistics lack a term of this segment";
  const TermScorer scorer = scorers_[field].ForTerm(global->second);
  block_max_.assign(BlockCount(static_cast<uint32_t>(doc_ids.size())), 0.0F);
  uint64_t collection_freq = 0;
  for (size_t i = 0; i < doc_ids.size(); ++i) {
    const float score = scorer.Score(freqs[i], norms_[field][doc_ids[i]]);
    block_max_[i / kBlockSize] = std::max(block_max_[i / kBlockSize], score);
    collection_freq += freqs[i];
  }
  const float list_max = *std::ranges::max_element(block_max_);
  postings_.clear();
  positions_.clear();
  AppendPostingsList({.doc_ids = doc_ids,
                      .freqs = freqs,
                      .positions = positions,
                      .block_max_scores = block_max_,
                      .list_max_score = list_max},
                     postings_, positions_);
  dictionary_.Add(key, {.doc_freq = static_cast<uint32_t>(doc_ids.size()),
                        .global_doc_freq = global->second,
                        .collection_freq = collection_freq,
                        .postings_offset = postings_file_.Size(),
                        .postings_bytes = postings_.size(),
                        .positions_offset = positions_file_.Size(),
                        .positions_bytes = positions_.size(),
                        .max_score = list_max});
  if (absl::Status status = postings_file_.Append(postings_); !status.ok()) {
    return status;
  }
  return positions_file_.Append(positions_);
}

absl::Status SegmentWriter::WriteWholeFile(std::string_view name, std::string_view contents,
                                           v1::SegmentMeta& meta) {
  absl::StatusOr<SegmentFile> file = SegmentFile::Create(*env_, dir_, name);
  if (!file.ok()) {
    return file.status();
  }
  if (absl::Status status = file->Append(contents); !status.ok()) {
    return status;
  }
  return file->Finish(meta);
}

absl::Status SegmentWriter::Finish() {
  DCHECK(global_ != nullptr) << "BeginTerms must come first";
  v1::SegmentMeta meta;
  meta.set_format_version(kSegmentFormatVersion);
  meta.set_segment_id(segment_id_);
  meta.set_analyzer_version(text::kAnalyzerVersion);
  meta.set_document_count(Documents());
  meta.set_global_stats_id(global_->id);
  meta.set_global_document_count(global_->documents);
  meta.set_bm25_k1(bm25_.k1);
  meta.set_bm25_b(bm25_.b);
  for (size_t field = 0; field < kFieldCount; ++field) {
    v1::FieldStats* stats = meta.add_fields();
    stats->set_name(std::string(kFieldNames[field]));
    stats->set_local_total_length(total_lengths_[field]);
    stats->set_global_total_length(global_->total_lengths[field]);
  }
  std::string norms;
  for (const std::vector<uint8_t>& field_norms : norms_) {
    norms.append(field_norms.begin(), field_norms.end());
  }
  std::string docmap;
  for (const uint64_t key : global_keys_) {
    AppendFixed64(key, docmap);
  }
  const std::array<std::function<absl::Status()>, 8> steps = {
      [&] { return stored_file_.Append(stored_.Finish()); },
      [&] { return stored_file_.Finish(meta); },
      [&] { return postings_file_.Finish(meta); },
      [&] { return positions_file_.Finish(meta); },
      [&] { return WriteWholeFile(kTermsIndexFile, dictionary_.Index(), meta); },
      [&] { return WriteWholeFile(kTermsDictFile, dictionary_.Dictionary(), meta); },
      [&] { return WriteWholeFile(kNormsFile, norms, meta); },
      [&] { return WriteWholeFile(kDocmapFile, docmap, meta); },
  };
  for (const auto& step : steps) {
    if (absl::Status status = step(); !status.ok()) {
      return status;
    }
  }
  v1::SegmentMeta unlisted;
  if (absl::Status status = WriteWholeFile(kMetaFile, meta.SerializeAsString(), unlisted);
      !status.ok()) {
    return status;
  }
  return env_->SyncDir(dir_);
}

}  // namespace osprey::index
