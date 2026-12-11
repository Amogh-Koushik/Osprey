#include "osprey/index/postings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "osprey/base/varint.h"
#include "osprey/index/bitpack.h"

namespace osprey::index {
namespace {

constexpr int kMaxQuantized = 255;

void AppendFullBlock(std::span<const uint32_t> doc_ids, std::span<const uint32_t> freqs,
                     uint32_t base, std::string& payload) {
  std::array<uint32_t, kBlockSize> values{};
  uint32_t next = base;
  for (size_t i = 0; i < kBlockSize; ++i) {
    values[i] = doc_ids[i] - next;
    next = doc_ids[i] + 1;
  }
  int width = MaxBitWidth(values);
  payload.push_back(static_cast<char>(width));
  PackBlock(values, width, payload);
  for (size_t i = 0; i < kBlockSize; ++i) {
    values[i] = freqs[i] - 1;
  }
  width = MaxBitWidth(values);
  payload.push_back(static_cast<char>(width));
  PackBlock(values, width, payload);
}

void AppendPartialBlock(std::span<const uint32_t> doc_ids, std::span<const uint32_t> freqs,
                        uint32_t base, std::string& payload) {
  uint32_t next = base;
  for (const uint32_t doc : doc_ids) {
    AppendVarint64(doc - next, payload);
    next = doc + 1;
  }
  for (const uint32_t freq : freqs) {
    AppendVarint64(freq - 1, payload);
  }
}

std::optional<uint32_t> ConsumeVarint32(std::string_view& input) {
  const std::optional<uint64_t> value = TryConsumeVarint64(input);
  if (!value.has_value() || *value > std::numeric_limits<uint32_t>::max()) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(*value);
}

}  // namespace

uint8_t QuantizeBlockMax(float block_max, float list_max) {
  if (block_max <= 0 || list_max <= 0) {
    return 0;
  }
  if (block_max >= list_max) {
    return kMaxQuantized;
  }
  int quantized = std::clamp(static_cast<int>(std::ceil(block_max / list_max * kMaxQuantized)), 0,
                             kMaxQuantized);
  // Float rounding in the division can land one step low; step up until the bound holds.
  while (quantized < kMaxQuantized &&
         DequantizeBlockMax(static_cast<uint8_t>(quantized), list_max) < block_max) {
    ++quantized;
  }
  return static_cast<uint8_t>(quantized);
}

float DequantizeBlockMax(uint8_t quantized, float list_max) {
  // 255 / 255 is exactly 1, so the largest step returns the list maximum itself.
  return list_max * (static_cast<float>(quantized) / static_cast<float>(kMaxQuantized));
}

void AppendPostingsList(const PostingsListInput& input, std::string& doc_stream,
                        std::string& pos_stream) {
  const size_t size = input.doc_ids.size();
  DCHECK_EQ(input.freqs.size(), size);
  DCHECK_EQ(input.block_max_scores.size(), BlockCount(static_cast<uint32_t>(size)));
  std::string payload;
  std::string positions;
  size_t next_position = 0;
  uint32_t base = 0;
  for (size_t begin = 0, block = 0; begin < size; begin += kBlockSize, ++block) {
    const size_t count = std::min(kBlockSize, size - begin);
    const auto doc_ids = input.doc_ids.subspan(begin, count);
    const auto freqs = input.freqs.subspan(begin, count);
    payload.clear();
    if (count == kBlockSize) {
      AppendFullBlock(doc_ids, freqs, base, payload);
    } else {
      AppendPartialBlock(doc_ids, freqs, base, payload);
    }
    positions.clear();
    for (const uint32_t freq : freqs) {
      uint32_t previous = 0;
      for (uint32_t i = 0; i < freq; ++i) {
        const uint32_t position = input.positions[next_position++];
        AppendVarint64(position - previous, positions);
        previous = position;
      }
    }
    const uint32_t last_doc = doc_ids.back();
    AppendVarint64(block == 0 ? last_doc : last_doc - (base - 1), doc_stream);
    AppendVarint64(payload.size(), doc_stream);
    AppendVarint64(positions.size(), doc_stream);
    doc_stream.push_back(
        static_cast<char>(QuantizeBlockMax(input.block_max_scores[block], input.list_max_score)));
    doc_stream += payload;
    pos_stream += positions;
    base = last_doc + 1;
  }
  DCHECK_EQ(next_position, input.positions.size());
}

PostingsCursor::PostingsCursor(std::string_view doc_stream, std::string_view pos_stream,
                               uint32_t doc_freq, float list_max_score)
    : doc_stream_(doc_stream),
      pos_stream_(pos_stream),
      doc_freq_(doc_freq),
      list_max_score_(list_max_score) {
  if (doc_freq_ == 0) {
    header_.last_doc = kEndDoc;
    return;
  }
  if (ReadHeader(0, 0, 0, 0)) {
    DecodeBlock();
  }
}

size_t PostingsCursor::BlockPostings(size_t block) const {
  const size_t blocks = BlockCount(doc_freq_);
  return block + 1 < blocks ? kBlockSize : doc_freq_ - ((blocks - 1) * kBlockSize);
}

bool PostingsCursor::ReadHeader(size_t offset, size_t pos_offset, uint32_t base, size_t block) {
  if (offset > doc_stream_.size()) {
    Fail("block header past the end of the postings");
    return false;
  }
  std::string_view input = doc_stream_.substr(offset);
  const size_t available = input.size();
  const std::optional<uint32_t> last_delta = ConsumeVarint32(input);
  const std::optional<uint32_t> payload_bytes = ConsumeVarint32(input);
  const std::optional<uint32_t> pos_bytes = ConsumeVarint32(input);
  if (!last_delta || !payload_bytes || !pos_bytes || input.empty() ||
      *payload_bytes > input.size() - 1) {
    Fail("truncated or damaged block header");
    return false;
  }
  const uint64_t last_doc = block == 0 ? *last_delta : uint64_t{base} - 1 + *last_delta;
  const size_t count = BlockPostings(block);
  if (last_doc >= kEndDoc || last_doc + 1 < uint64_t{base} + count) {
    Fail("block's last doc id is out of order");
    return false;
  }
  ++headers_read_;
  header_ = {.block = block,
             .payload_offset = offset + (available - input.size()) + 1,
             .payload_bytes = *payload_bytes,
             .pos_offset = pos_offset,
             .pos_bytes = *pos_bytes,
             .base = base,
             .last_doc = static_cast<uint32_t>(last_doc),
             .max_score = static_cast<uint8_t>(input.front())};
  return true;
}

void PostingsCursor::AdvanceHeader() {
  const HeaderState current = header_;
  if (current.block + 1 >= BlockCount(doc_freq_)) {
    header_.block = current.block + 1;
    header_.last_doc = kEndDoc;
    return;
  }
  ReadHeader(current.payload_offset + current.payload_bytes, current.pos_offset + current.pos_bytes,
             current.last_doc + 1, current.block + 1);
}

void PostingsCursor::Fail(std::string_view what) {
  if (status_.ok()) {
    status_ = absl::DataLossError(absl::StrCat("postings: ", what));
  }
  doc_ = kEndDoc;
  header_.block = BlockCount(doc_freq_);
  header_.last_doc = kEndDoc;
  decoded_count_ = 0;
  index_ = 0;
}

void PostingsCursor::DecodeBlock() {
  const std::string_view payload =
      doc_stream_.substr(header_.payload_offset, header_.payload_bytes);
  const size_t count = BlockPostings(header_.block);
  const bool decoded =
      count == kBlockSize ? DecodeFullBlock(payload) : DecodePartialBlock(payload, count);
  if (!decoded) {
    return;
  }
  if (doc_ids_[count - 1] != header_.last_doc) {
    Fail("block contents disagree with its header");
    return;
  }
  ++blocks_decoded_;
  postings_decoded_ += count;
  decoded_header_ = header_;
  decoded_count_ = count;
  index_ = 0;
  doc_ = doc_ids_[0];
}

bool PostingsCursor::DecodeFullBlock(std::string_view payload) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(payload.data());
  const int doc_width = payload.empty() ? -1 : bytes[0];
  if (doc_width < 0 || doc_width > 32 || payload.size() < 1 + PackedBytes(doc_width) + 1) {
    Fail("bad doc-id bit width");
    return false;
  }
  const size_t freq_offset = 1 + PackedBytes(doc_width);
  const int freq_width = bytes[freq_offset];
  if (freq_width > 32 || payload.size() != freq_offset + 1 + PackedBytes(freq_width)) {
    Fail("bad frequency bit width");
    return false;
  }
  UnpackBlock(doc_width, bytes + 1, doc_ids_);
  UnpackBlock(freq_width, bytes + freq_offset + 1, freqs_);
  uint64_t next = header_.base;
  for (size_t i = 0; i < kBlockSize; ++i) {
    next += doc_ids_[i];
    if (next >= kEndDoc) {
      Fail("doc id overflow");
      return false;
    }
    doc_ids_[i] = static_cast<uint32_t>(next);
    ++next;
    if (freqs_[i] == std::numeric_limits<uint32_t>::max()) {
      Fail("frequency overflow");
      return false;
    }
    freqs_[i] += 1;
  }
  return true;
}

bool PostingsCursor::DecodePartialBlock(std::string_view payload, size_t count) {
  uint64_t next = header_.base;
  for (size_t i = 0; i < count; ++i) {
    const std::optional<uint32_t> gap = ConsumeVarint32(payload);
    if (!gap || next + *gap >= kEndDoc) {
      Fail("damaged doc-id gaps");
      return false;
    }
    next += *gap;
    doc_ids_[i] = static_cast<uint32_t>(next);
    ++next;
  }
  for (size_t i = 0; i < count; ++i) {
    const std::optional<uint32_t> freq = ConsumeVarint32(payload);
    if (!freq || *freq == std::numeric_limits<uint32_t>::max()) {
      Fail("damaged frequencies");
      return false;
    }
    freqs_[i] = *freq + 1;
  }
  if (!payload.empty()) {
    Fail("trailing bytes in a block");
    return false;
  }
  return true;
}

void PostingsCursor::Next() {
  if (doc_ == kEndDoc) {
    return;
  }
  if (++index_ < decoded_count_) {
    doc_ = doc_ids_[index_];
    return;
  }
  // A shallow move may have taken the header past the next block; resume from the decoded one.
  header_ = decoded_header_;
  AdvanceHeader();
  if (header_.last_doc == kEndDoc) {
    doc_ = kEndDoc;
    return;
  }
  DecodeBlock();
}

void PostingsCursor::ShallowNextGeq(uint32_t target) {
  while (header_.last_doc < target) {
    AdvanceHeader();
  }
}

void PostingsCursor::NextGeq(uint32_t target) {
  if (doc_ >= target) {
    return;
  }
  if (target <= decoded_header_.last_doc) {
    SeekInBlock(target);
    return;
  }
  if (target < header_.base) {
    header_ = decoded_header_;
  }
  ShallowNextGeq(target);
  if (header_.last_doc == kEndDoc) {
    doc_ = kEndDoc;
    return;
  }
  DecodeBlock();
  if (doc_ == kEndDoc) {
    return;
  }
  SeekInBlock(target);
}

// Galloping search: probe 1, 2, 4, ... entries ahead until one reaches the target, then binary
// search the last gap. A target close by costs a few comparisons, a far one O(log distance).
// The block's last doc id is at least the target, so the search always lands inside the block.
void PostingsCursor::SeekInBlock(uint32_t target) {
  size_t low = index_;
  size_t step = 1;
  while (low + step < decoded_count_ && doc_ids_[low + step] < target) {
    low += step;
    step *= 2;
  }
  const size_t high = std::min(low + step, decoded_count_ - 1);
  auto* const begin = doc_ids_.begin() + static_cast<ptrdiff_t>(low);
  auto* const end = doc_ids_.begin() + static_cast<ptrdiff_t>(high) + 1;
  index_ = static_cast<size_t>(std::lower_bound(begin, end, target) - doc_ids_.begin());
  doc_ = doc_ids_[index_];
}

float PostingsCursor::BlockMaxScore() const {
  return header_.last_doc == kEndDoc ? 0 : DequantizeBlockMax(header_.max_score, list_max_score_);
}

bool PostingsCursor::DecodePositions() {
  const HeaderState& header = decoded_header_;
  if (header.pos_offset > pos_stream_.size() ||
      header.pos_bytes > pos_stream_.size() - header.pos_offset) {
    Fail("positions past the end of the file");
    return false;
  }
  std::string_view input = pos_stream_.substr(header.pos_offset, header.pos_bytes);
  block_positions_.clear();
  position_starts_.resize(decoded_count_);
  for (size_t i = 0; i < decoded_count_; ++i) {
    position_starts_[i] = static_cast<uint32_t>(block_positions_.size());
    uint64_t position = 0;
    for (uint32_t occurrence = 0; occurrence < freqs_[i]; ++occurrence) {
      const std::optional<uint32_t> delta = ConsumeVarint32(input);
      if (!delta || position + *delta > std::numeric_limits<uint32_t>::max()) {
        Fail("damaged positions");
        return false;
      }
      position += *delta;
      block_positions_.push_back(static_cast<uint32_t>(position));
    }
  }
  if (!input.empty()) {
    Fail("trailing bytes in a positions block");
    return false;
  }
  positions_block_ = header.block;
  return true;
}

std::span<const uint32_t> PostingsCursor::Positions() {
  if (doc_ == kEndDoc) {
    return {};
  }
  if (positions_block_ != decoded_header_.block && !DecodePositions()) {
    return {};
  }
  return std::span(block_positions_).subspan(position_starts_[index_], freqs_[index_]);
}

}  // namespace osprey::index
