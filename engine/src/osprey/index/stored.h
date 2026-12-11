#ifndef OSPREY_INDEX_STORED_H_
#define OSPREY_INDEX_STORED_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "osprey/index/block_source.h"

namespace osprey::index {

struct StoredDocument {
  std::string title;
  std::string text;

  friend bool operator==(const StoredDocument&, const StoredDocument&) = default;
};

// Builds the `stored` file: documents in doc-id order, packed into blocks of about
// kStoredBlockBytes before compression, each block one zstd frame with a content checksum. After
// the blocks comes an index of (fixed64 block offset, fixed32 first doc id) per block and a
// trailer of fixed32 block count and fixed32 document count. Inside a block each document is a
// length-prefixed title and a length-prefixed text.
class StoredWriter {
 public:
  static constexpr size_t kStoredBlockBytes = size_t{16} * 1024;

  void Add(std::string_view title, std::string_view text);
  // Hands over the bytes of the blocks completed so far, so a caller can write them out while
  // documents keep arriving; offsets in the index stay relative to the start of the file.
  [[nodiscard]] std::string TakeBytes();
  // Returns the rest of the file (every byte not yet taken); the writer is spent afterwards.
  [[nodiscard]] std::string Finish();

 private:
  void FlushBlock();

  std::string file_;
  std::string block_;
  std::vector<uint64_t> block_offsets_;
  std::vector<uint32_t> block_first_docs_;
  uint64_t taken_ = 0;
  uint32_t documents_ = 0;
  uint32_t block_first_doc_ = 0;
};

// Reads documents back. Keeps the block index in memory and fetches one block per Get through
// the BlockSource, which must outlive it. Thread-safe: Get keeps its state on the stack.
class StoredReader {
 public:
  static absl::StatusOr<StoredReader> Open(const BlockSource& source);

  [[nodiscard]] absl::StatusOr<StoredDocument> Get(uint32_t doc) const;
  [[nodiscard]] uint32_t Documents() const { return documents_; }

 private:
  StoredReader(const BlockSource* source, std::vector<uint64_t> offsets,
               std::vector<uint32_t> first_docs, uint64_t blocks_end, uint32_t documents)
      : source_(source),
        block_offsets_(std::move(offsets)),
        block_first_docs_(std::move(first_docs)),
        blocks_end_(blocks_end),
        documents_(documents) {}

  const BlockSource* source_;
  std::vector<uint64_t> block_offsets_;
  std::vector<uint32_t> block_first_docs_;
  uint64_t blocks_end_;
  uint32_t documents_;
};

}  // namespace osprey::index

#endif  // OSPREY_INDEX_STORED_H_
