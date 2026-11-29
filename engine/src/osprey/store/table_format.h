#ifndef OSPREY_STORE_TABLE_FORMAT_H_
#define OSPREY_STORE_TABLE_FORMAT_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "osprey/store/block.h"
#include "osprey/store/env.h"

namespace osprey::store {

// An SSTable is [data blocks][filter block][index block][footer]. Every block is followed by a
// 5-byte trailer: compression type (1 byte) and CRC32C (4 bytes) of the stored block and its
// type byte. The footer holds the filter and index block handles, zero padding to 40 bytes, and
// an 8-byte magic number.
inline constexpr size_t kBlockTrailerBytes = 5;
inline constexpr size_t kFooterBytes = 48;
inline constexpr size_t kFooterHandleBytes = 40;
inline constexpr uint64_t kTableMagic = 0x4f53505259534154ULL;  // "OSPRYSAT" little-endian
// A decompressed block larger than this can only come from damage.
inline constexpr size_t kMaxBlockBytes = size_t{64} << 20;

enum class CompressionType : uint8_t { kNone = 0, kZstd = 1 };

// Where a block lives in the file; the size excludes the trailer.
struct BlockHandle {
  uint64_t offset = 0;
  uint64_t size = 0;
};

void AppendBlockHandle(const BlockHandle& handle, std::string& out);
[[nodiscard]] absl::StatusOr<BlockHandle> ConsumeBlockHandle(std::string_view& input);

struct Footer {
  BlockHandle filter;
  BlockHandle index;
};

[[nodiscard]] std::string EncodeFooter(const Footer& footer);
[[nodiscard]] absl::StatusOr<Footer> DecodeFooter(std::string_view bytes);

// Reads the bytes of a block, checks its CRC32C and decompresses it.
[[nodiscard]] absl::StatusOr<std::string> ReadBlockContents(const RandomAccessFile& file,
                                                            const BlockHandle& handle);

}  // namespace osprey::store

#endif  // OSPREY_STORE_TABLE_FORMAT_H_
