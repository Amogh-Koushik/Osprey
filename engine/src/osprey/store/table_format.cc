#include "osprey/store/table_format.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/crc/crc32c.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/base/coding.h"
#include "osprey/base/varint.h"
#include "osprey/store/env.h"
#include "zstd.h"

namespace osprey::store {

void AppendBlockHandle(const BlockHandle& handle, std::string& out) {
  AppendVarint64(handle.offset, out);
  AppendVarint64(handle.size, out);
}

absl::StatusOr<BlockHandle> ConsumeBlockHandle(std::string_view& input) {
  std::string_view rest = input;
  const absl::StatusOr<uint64_t> offset = ConsumeVarint64(rest);
  if (!offset.ok()) {
    return offset.status();
  }
  const absl::StatusOr<uint64_t> size = ConsumeVarint64(rest);
  if (!size.ok()) {
    return size.status();
  }
  input = rest;
  return BlockHandle{.offset = *offset, .size = *size};
}

std::string EncodeFooter(const Footer& footer) {
  std::string out;
  AppendBlockHandle(footer.filter, out);
  AppendBlockHandle(footer.index, out);
  out.resize(kFooterHandleBytes, '\0');
  AppendFixed64(kTableMagic, out);
  return out;
}

absl::StatusOr<Footer> DecodeFooter(std::string_view bytes) {
  if (bytes.size() != kFooterBytes) {
    return absl::DataLossError("table footer has the wrong size");
  }
  if (DecodeFixed64(bytes.data() + kFooterHandleBytes) != kTableMagic) {
    return absl::DataLossError("table footer has the wrong magic number");
  }
  std::string_view handles = bytes.substr(0, kFooterHandleBytes);
  const absl::StatusOr<BlockHandle> filter = ConsumeBlockHandle(handles);
  if (!filter.ok()) {
    return filter.status();
  }
  const absl::StatusOr<BlockHandle> index = ConsumeBlockHandle(handles);
  if (!index.ok()) {
    return index.status();
  }
  return Footer{.filter = *filter, .index = *index};
}

absl::StatusOr<std::string> ReadBlockContents(const RandomAccessFile& file,
                                              const BlockHandle& handle) {
  if (handle.size > kMaxBlockBytes) {
    return absl::DataLossError("block handle names an impossible size");
  }
  const size_t stored = handle.size + kBlockTrailerBytes;
  std::string buffer(stored, '\0');
  const absl::StatusOr<std::string_view> read = file.Read(handle.offset, stored, buffer.data());
  if (!read.ok()) {
    return read.status();
  }
  if (read->size() != stored) {
    return absl::DataLossError("block extends past the end of the table");
  }
  const std::string_view bytes = *read;
  const uint32_t expected = DecodeFixed32(bytes.data() + handle.size + 1);
  const auto actual = static_cast<uint32_t>(absl::ComputeCrc32c(bytes.substr(0, handle.size + 1)));
  if (actual != expected) {
    return absl::DataLossError("block checksum mismatch");
  }
  const auto type = static_cast<CompressionType>(bytes[handle.size]);
  if (type == CompressionType::kNone) {
    return std::string(bytes.substr(0, handle.size));
  }
  if (type != CompressionType::kZstd) {
    return absl::DataLossError("block has an unknown compression type");
  }
  const uint64_t frame_size = ZSTD_getFrameContentSize(bytes.data(), handle.size);
  if (frame_size == ZSTD_CONTENTSIZE_ERROR || frame_size == ZSTD_CONTENTSIZE_UNKNOWN ||
      frame_size > kMaxBlockBytes) {
    return absl::DataLossError("compressed block has an invalid size");
  }
  std::string contents(frame_size, '\0');
  const size_t produced =
      ZSTD_decompress(contents.data(), contents.size(), bytes.data(), handle.size);
  if (ZSTD_isError(produced) != 0U || produced != frame_size) {
    return absl::DataLossError("compressed block does not decompress");
  }
  return contents;
}

}  // namespace osprey::store
