#ifndef OSPREY_INDEX_SEGMENT_WRITER_H_
#define OSPREY_INDEX_SEGMENT_WRITER_H_

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/index/bm25.h"
#include "osprey/index/dictionary.h"
#include "osprey/index/segment_format.h"
#include "osprey/index/stored.h"
#include "osprey/store/env.h"
#include "osprey/v1/segment.pb.h"

namespace osprey::index {

// Collection-wide counts that make scores comparable across shards. Keys of `doc_freqs` are
// FieldKey(field, term).
struct GlobalStatistics {
  std::string id;
  uint64_t documents = 0;
  std::array<uint64_t, kFieldCount> total_lengths{};
  absl::flat_hash_map<std::string, uint64_t> doc_freqs;
};

// Sums shard statistics into one collection's, as the build coordinator does.
GlobalStatistics MergeStatistics(std::string id, std::span<const GlobalStatistics> shards);

// A segment file being written: buffered appends, a running CRC32C, and on Finish a sync and an
// entry in the segment's metadata.
class SegmentFile {
 public:
  static absl::StatusOr<SegmentFile> Create(store::Env& env, const std::string& dir,
                                            std::string_view name);
  absl::Status Append(std::string_view bytes);
  absl::Status Finish(v1::SegmentMeta& meta);
  [[nodiscard]] uint64_t Size() const { return size_; }

 private:
  SegmentFile(std::unique_ptr<store::WritableFile> file, std::string_view name)
      : file_(std::move(file)), name_(name) {}

  absl::Status Flush();

  std::unique_ptr<store::WritableFile> file_;
  std::string name_;
  std::string buffer_;
  uint64_t size_ = 0;
  uint32_t crc_ = 0;
};

// Writes one segment directory in two phases: every document first, in doc-id order, since
// block maxima need all lengths; then every term in increasing key order. Stored text goes to
// disk as documents arrive and postings as terms arrive, so memory does not grow with the
// segment. meta.pb is written last by Finish, so a directory with meta.pb is complete.
// Not thread-safe.
class SegmentWriter {
 public:
  // `dir` must not exist yet.
  static absl::StatusOr<std::unique_ptr<SegmentWriter>> Create(store::Env& env, std::string dir,
                                                               std::string segment_id,
                                                               Bm25Params bm25);

  absl::Status AddDocument(uint64_t global_key, const std::array<uint32_t, kFieldCount>& lengths,
                           std::string_view title, std::string_view body);
  [[nodiscard]] uint32_t Documents() const { return static_cast<uint32_t>(global_keys_.size()); }
  [[nodiscard]] const std::array<uint64_t, kFieldCount>& TotalLengths() const {
    return total_lengths_;
  }

  // Ends the document phase. `global` must hold every key this segment will add.
  void BeginTerms(const GlobalStatistics& global);
  absl::Status AddTerm(std::string_view key, std::span<const uint32_t> doc_ids,
                       std::span<const uint32_t> freqs, std::span<const uint32_t> positions);
  absl::Status Finish();

 private:
  SegmentWriter(store::Env* env, std::string dir, std::string segment_id, Bm25Params bm25,
                SegmentFile stored, SegmentFile postings, SegmentFile positions)
      : env_(env),
        dir_(std::move(dir)),
        segment_id_(std::move(segment_id)),
        bm25_(bm25),
        stored_file_(std::move(stored)),
        postings_file_(std::move(postings)),
        positions_file_(std::move(positions)) {}

  absl::Status WriteWholeFile(std::string_view name, std::string_view contents,
                              v1::SegmentMeta& meta);

  store::Env* env_;
  std::string dir_;
  std::string segment_id_;
  Bm25Params bm25_;
  SegmentFile stored_file_;
  SegmentFile postings_file_;
  SegmentFile positions_file_;
  StoredWriter stored_;
  std::array<std::vector<uint8_t>, kFieldCount> norms_;
  std::array<uint64_t, kFieldCount> total_lengths_{};
  std::vector<uint64_t> global_keys_;

  const GlobalStatistics* global_ = nullptr;
  std::vector<Bm25> scorers_;
  DictionaryWriter dictionary_;
  std::string postings_;
  std::string positions_;
  std::vector<float> block_max_;
};

}  // namespace osprey::index

#endif  // OSPREY_INDEX_SEGMENT_WRITER_H_
