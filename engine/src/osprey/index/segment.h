#ifndef OSPREY_INDEX_SEGMENT_H_
#define OSPREY_INDEX_SEGMENT_H_

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/index/block_source.h"
#include "osprey/index/bm25.h"
#include "osprey/index/dictionary.h"
#include "osprey/index/postings.h"
#include "osprey/index/segment_format.h"
#include "osprey/index/stored.h"
#include "osprey/store/env.h"
#include "osprey/v1/segment.pb.h"

namespace osprey::index {

enum class IoMode : uint8_t { kMmap, kPread };

struct SegmentOptions {
  // kMmap maps files by path and so needs a segment on the local filesystem; it measured fastest
  // for an index held in memory. kPread reads through the Env and works anywhere, including the
  // in-memory Env of tests.
  IoMode io = IoMode::kMmap;
  // Reads every file once at open and compares its CRC32C with meta.pb.
  bool verify_checksums = true;
};

// A term's postings and the bytes they are read from. Heap-allocated so the cursor's views into
// the buffers stay valid however the owner moves it.
class TermPostings {
 public:
  TermPostings() = default;
  TermPostings(const TermPostings&) = delete;
  TermPostings& operator=(const TermPostings&) = delete;
  TermPostings(TermPostings&&) = delete;
  TermPostings& operator=(TermPostings&&) = delete;
  ~TermPostings() = default;

  PostingsCursor& Cursor() { return *cursor_; }

 private:
  friend class Segment;

  std::string doc_bytes_;
  std::string pos_bytes_;
  std::unique_ptr<PostingsCursor> cursor_;
};

// An open, immutable segment directory. Dictionary, norms and docmap live in memory; postings and
// stored text are read through BlockSources. Thread-safe for concurrent queries.
class Segment {
 public:
  static absl::StatusOr<std::unique_ptr<Segment>> Open(store::Env& env, const std::string& dir,
                                                       const SegmentOptions& options);

  [[nodiscard]] uint32_t Documents() const { return meta_.document_count(); }
  [[nodiscard]] const v1::SegmentMeta& Meta() const { return meta_; }
  [[nodiscard]] const Bm25& Bm25For(Field field) const {
    return scorers_[static_cast<size_t>(field)];
  }
  [[nodiscard]] std::span<const uint8_t> Norms(Field field) const;
  [[nodiscard]] uint64_t GlobalKey(uint32_t doc) const { return docmap_[doc]; }

  [[nodiscard]] absl::StatusOr<std::optional<TermInfo>> FindTerm(Field field,
                                                                 std::string_view term) const;
  [[nodiscard]] absl::StatusOr<std::unique_ptr<TermPostings>> OpenPostings(
      const TermInfo& info, bool with_positions) const;
  [[nodiscard]] absl::StatusOr<StoredDocument> Stored(uint32_t doc) const;

  // Visits every (field, term, info) in key order; `visit` returns false to stop.
  template <typename Visitor>
  absl::Status ForEachTerm(Visitor visit) const {
    return dictionary_->ForEach([&](std::string_view key, const TermInfo& info) {
      return visit(static_cast<Field>(key[0]), key.substr(1), info);
    });
  }

 private:
  Segment() = default;

  absl::Status LoadMeta(store::Env& env, const std::string& dir);
  absl::Status CheckFiles(store::Env& env, const std::string& dir, const SegmentOptions& options);
  absl::Status LoadInMemoryParts(store::Env& env, const std::string& dir);
  absl::Status OpenSources(store::Env& env, const std::string& dir, IoMode io);

  v1::SegmentMeta meta_;
  std::string terms_dict_;
  std::unique_ptr<Dictionary> dictionary_;
  std::vector<uint8_t> norms_;
  std::vector<uint64_t> docmap_;
  std::vector<Bm25> scorers_;
  std::unique_ptr<BlockSource> postings_;
  std::unique_ptr<BlockSource> positions_;
  std::unique_ptr<BlockSource> stored_source_;
  std::unique_ptr<StoredReader> stored_;
};

}  // namespace osprey::index

#endif  // OSPREY_INDEX_SEGMENT_H_
