#include "osprey/index/stored.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "osprey/base/coding.h"
#include "osprey/base/varint.h"
#include "osprey/index/block_source.h"
#include "zstd.h"

namespace osprey::index {
namespace {

constexpr size_t kTrailerBytes = 8;
constexpr size_t kIndexEntryBytes = 12;
// Stored text is read only for the few results a page shows, so it favours size over speed.
constexpr int kZstdLevel = 3;
// A block never decompresses to more than this; a larger claimed size is damage, not data.
constexpr uint64_t kMaxBlockBytes = 64ULL << 20;

absl::Status Damaged(std::string_view what) {
  return absl::DataLossError(absl::StrCat("stored: ", what));
}

std::optional<std::string_view> ConsumeLengthPrefixed(std::string_view& input) {
  const std::optional<uint64_t> length = TryConsumeVarint64(input);
  if (!length || *length > input.size()) {
    return std::nullopt;
  }
  const std::string_view value = input.substr(0, *length);
  input.remove_prefix(*length);
  return value;
}

}  // namespace

void StoredWriter::Add(std::string_view title, std::string_view text) {
  AppendLengthPrefixed(title, block_);
  AppendLengthPrefixed(text, block_);
  ++documents_;
  if (block_.size() >= kStoredBlockBytes) {
    FlushBlock();
  }
}

void StoredWriter::FlushBlock() {
  if (block_.empty()) {
    return;
  }
  ZSTD_CCtx* context = ZSTD_createCCtx();
  CHECK(context != nullptr);
  ZSTD_CCtx_setParameter(context, ZSTD_c_compressionLevel, kZstdLevel);
  // The frame's checksum lets a reader tell a damaged block from a valid one.
  ZSTD_CCtx_setParameter(context, ZSTD_c_checksumFlag, 1);
  std::string compressed(ZSTD_compressBound(block_.size()), '\0');
  const size_t size =
      ZSTD_compress2(context, compressed.data(), compressed.size(), block_.data(), block_.size());
  ZSTD_freeCCtx(context);
  CHECK(!ZSTD_isError(size)) << ZSTD_getErrorName(size);
  block_offsets_.push_back(taken_ + file_.size());
  block_first_docs_.push_back(block_first_doc_);
  file_.append(compressed.data(), size);
  block_.clear();
  block_first_doc_ = documents_;
}

std::string StoredWriter::TakeBytes() {
  taken_ += file_.size();
  return std::exchange(file_, {});
}

std::string StoredWriter::Finish() {
  FlushBlock();
  for (size_t block = 0; block < block_offsets_.size(); ++block) {
    AppendFixed64(block_offsets_[block], file_);
    AppendFixed32(block_first_docs_[block], file_);
  }
  AppendFixed32(static_cast<uint32_t>(block_offsets_.size()), file_);
  AppendFixed32(documents_, file_);
  return std::move(file_);
}

absl::StatusOr<StoredReader> StoredReader::Open(const BlockSource& source) {
  const uint64_t size = source.Size();
  std::string scratch;
  if (size < kTrailerBytes) {
    return Damaged("file shorter than its trailer");
  }
  absl::StatusOr<std::string_view> trailer =
      source.Read(size - kTrailerBytes, kTrailerBytes, scratch);
  if (!trailer.ok()) {
    return trailer.status();
  }
  // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): reads 4 bytes, not a C string.
  const uint32_t blocks = DecodeFixed32(trailer->data());
  const uint32_t documents = DecodeFixed32(trailer->data() + 4);
  const uint64_t index_bytes = uint64_t{blocks} * kIndexEntryBytes;
  if (index_bytes > size - kTrailerBytes || (blocks == 0) != (documents == 0)) {
    return Damaged("block count disagrees with the file");
  }
  const uint64_t blocks_end = size - kTrailerBytes - index_bytes;
  absl::StatusOr<std::string_view> index = source.Read(blocks_end, index_bytes, scratch);
  if (!index.ok()) {
    return index.status();
  }
  std::vector<uint64_t> offsets(blocks);
  std::vector<uint32_t> first_docs(blocks);
  for (uint32_t block = 0; block < blocks; ++block) {
    const char* entry = index->data() + (block * kIndexEntryBytes);
    offsets[block] = DecodeFixed64(entry);
    first_docs[block] = DecodeFixed32(entry + 8);
    const bool ordered = block == 0 ? offsets[0] == 0 && first_docs[0] == 0
                                    : offsets[block] > offsets[block - 1] &&
                                          first_docs[block] > first_docs[block - 1];
    if (!ordered || offsets[block] >= blocks_end || first_docs[block] >= documents) {
      return Damaged("block index out of order");
    }
  }
  return StoredReader(&source, std::move(offsets), std::move(first_docs), blocks_end, documents);
}

absl::StatusOr<StoredDocument> StoredReader::Get(uint32_t doc) const {
  if (doc >= documents_) {
    return absl::OutOfRangeError(absl::StrCat("no stored document ", doc));
  }
  const auto block = static_cast<size_t>(std::ranges::upper_bound(block_first_docs_, doc) -
                                         block_first_docs_.begin() - 1);
  const bool last = block + 1 == block_offsets_.size();
  const uint64_t end = last ? blocks_end_ : block_offsets_[block + 1];
  const uint32_t block_documents =
      (last ? documents_ : block_first_docs_[block + 1]) - block_first_docs_[block];
  std::string scratch;
  absl::StatusOr<std::string_view> compressed =
      source_->Read(block_offsets_[block], end - block_offsets_[block], scratch);
  if (!compressed.ok()) {
    return compressed.status();
  }
  const uint64_t content_size = ZSTD_getFrameContentSize(compressed->data(), compressed->size());
  if (content_size == ZSTD_CONTENTSIZE_ERROR || content_size == ZSTD_CONTENTSIZE_UNKNOWN ||
      content_size > kMaxBlockBytes) {
    return Damaged("bad block frame");
  }
  std::string block_bytes(content_size, '\0');
  const size_t decompressed = ZSTD_decompress(block_bytes.data(), block_bytes.size(),
                                              compressed->data(), compressed->size());
  if ((ZSTD_isError(decompressed) != 0U) || decompressed != content_size) {
    return Damaged("block fails to decompress or its checksum");
  }
  // Every document of the block is parsed, so a damaged index that shifts doc ids between
  // blocks shows up as a count mismatch instead of returning a neighbour's text.
  std::string_view input = block_bytes;
  StoredDocument result;
  for (uint32_t i = 0; i < block_documents; ++i) {
    const std::optional<std::string_view> title = ConsumeLengthPrefixed(input);
    const std::optional<std::string_view> text = ConsumeLengthPrefixed(input);
    if (!title || !text) {
      return Damaged("block holds fewer documents than its index says");
    }
    if (block_first_docs_[block] + i == doc) {
      result = {.title = std::string(*title), .text = std::string(*text)};
    }
  }
  if (!input.empty()) {
    return Damaged("block holds more documents than its index says");
  }
  return result;
}

}  // namespace osprey::index
