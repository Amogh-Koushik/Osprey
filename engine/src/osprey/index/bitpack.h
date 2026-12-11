#ifndef OSPREY_INDEX_BITPACK_H_
#define OSPREY_INDEX_BITPACK_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace osprey::index {

inline constexpr size_t kBlockSize = 128;

constexpr size_t PackedBytes(int width) { return 16 * static_cast<size_t>(width); }

int MaxBitWidth(std::span<const uint32_t, kBlockSize> values);

void PackBlock(std::span<const uint32_t, kBlockSize> values, int width, std::string& out);

void UnpackBlock(int width, const uint8_t* in, std::span<uint32_t, kBlockSize> out);

}  // namespace osprey::index

#endif  // OSPREY_INDEX_BITPACK_H_
