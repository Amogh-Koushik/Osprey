#ifndef OSPREY_INDEX_POSTINGS_H_
#define OSPREY_INDEX_POSTINGS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "osprey/index/bitpack.h"

namespace osprey::index {

inline constexpr uint32_t kEndDoc = std::numeric_limits<uint32_t>::max();

// Block maxima are stored in 8 bits as a fraction of the list's maximum score. Quantizing rounds
// up, so the stored bound never falls below the true block maximum; rounding down would let
// Block-Max WAND skip a block that holds a top-k document.
uint8_t QuantizeBlockMax(float block_max, float list_max);
float DequantizeBlockMax(uint8_t quantized, float list_max);

// One term's postings, ready to encode. `positions` holds freqs[i] ascending token positions for
// document i, concatenated in document order. `block_max_scores` holds the highest score of each
// block of kBlockSize postings (the last block may be partial).
struct PostingsListInput {
  std::span<const uint32_t> doc_ids;
  std::span<const uint32_t> freqs;
  std::span<const uint32_t> positions;
  std::span<const float> block_max_scores;
  float list_max_score = 0;
};

// Appends one list to the doc-id stream and the positions stream. Each block of 128 postings is
//   varint  last doc id minus the previous block's last doc id (the first block stores its own)
//   varint  payload bytes, varint positions bytes, byte quantized block maximum
//   payload full block: width byte, packed doc gaps minus one, width byte, packed freqs minus one
//           last partial block: VByte gaps minus one, then VByte freqs minus one
// so a cursor can hop over a block by reading its header alone. Positions are VByte deltas from
// the previous position of the same document, grouped per block.
void AppendPostingsList(const PostingsListInput& input, std::string& doc_stream,
                        std::string& pos_stream);

inline size_t BlockCount(uint32_t doc_freq) { return (doc_freq + kBlockSize - 1) / kBlockSize; }

// Reads one list encoded by AppendPostingsList, document at a time. `doc_stream` and `pos_stream`
// start at the list's offsets and may run to the end of their files; every read is checked
// against them. Damage makes the cursor end early with a DataLoss status, which the caller checks
// once after the loop instead of once per posting. Not thread-safe; one cursor per query.
class PostingsCursor {
 public:
  PostingsCursor(std::string_view doc_stream, std::string_view pos_stream, uint32_t doc_freq,
                 float list_max_score);

  [[nodiscard]] uint32_t Doc() const { return doc_; }
  [[nodiscard]] uint32_t Freq() const { return freqs_[index_]; }
  [[nodiscard]] uint32_t DocFreq() const { return doc_freq_; }
  [[nodiscard]] float ListMaxScore() const { return list_max_score_; }
  [[nodiscard]] const absl::Status& Status() const { return status_; }

  void Next();
  // Moves to the first document at or after `target`; never moves backwards.
  void NextGeq(uint32_t target);

  // Moves the block pointer, reading headers only, to the block that could hold `target`, so
  // the caller can test its maximum before paying to decode it. The current document stays put.
  void ShallowNextGeq(uint32_t target);
  [[nodiscard]] uint32_t BlockLastDoc() const { return header_.last_doc; }
  [[nodiscard]] float BlockMaxScore() const;

  // Positions of the current document, ascending.
  [[nodiscard]] std::span<const uint32_t> Positions();

  // Work done so far, for benchmarks: blocks decoded, postings in them, block headers read.
  [[nodiscard]] uint64_t BlocksDecoded() const { return blocks_decoded_; }
  [[nodiscard]] uint64_t PostingsDecoded() const { return postings_decoded_; }
  [[nodiscard]] uint64_t HeadersRead() const { return headers_read_; }

 private:
  // Where a block's header placed it. `base` is the previous block's last doc id plus one, the
  // value the block's first gap is measured from.
  struct HeaderState {
    size_t block = 0;
    size_t payload_offset = 0;
    size_t payload_bytes = 0;
    size_t pos_offset = 0;
    size_t pos_bytes = 0;
    uint32_t base = 0;
    uint32_t last_doc = 0;
    uint8_t max_score = 0;
  };

  [[nodiscard]] size_t BlockPostings(size_t block) const;
  bool ReadHeader(size_t offset, size_t pos_offset, uint32_t base, size_t block);
  void AdvanceHeader();
  void DecodeBlock();
  bool DecodeFullBlock(std::string_view payload);
  bool DecodePartialBlock(std::string_view payload, size_t count);
  bool DecodePositions();
  void Fail(std::string_view what);
  void SeekInBlock(uint32_t target);

  std::string_view doc_stream_;
  std::string_view pos_stream_;
  uint32_t doc_freq_;
  float list_max_score_;
  absl::Status status_;

  // The header of the block holding the current document, and the header the last shallow move
  // reached, which may be further on.
  HeaderState decoded_header_;
  HeaderState header_;

  size_t decoded_count_ = 0;
  size_t index_ = 0;
  uint32_t doc_ = kEndDoc;
  std::array<uint32_t, kBlockSize> doc_ids_{};
  std::array<uint32_t, kBlockSize> freqs_{};

  uint64_t blocks_decoded_ = 0;
  uint64_t postings_decoded_ = 0;
  uint64_t headers_read_ = 0;

  size_t positions_block_ = std::numeric_limits<size_t>::max();
  std::vector<uint32_t> block_positions_;
  std::vector<uint32_t> position_starts_;
};

}  // namespace osprey::index

#endif  // OSPREY_INDEX_POSTINGS_H_
