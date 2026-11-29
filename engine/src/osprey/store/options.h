#ifndef OSPREY_STORE_OPTIONS_H_
#define OSPREY_STORE_OPTIONS_H_

#include <cstddef>

#include "osprey/store/table_format.h"

namespace osprey::store {

struct TableOptions {
  // Target uncompressed size of a data block (DESIGN.md section 7.2).
  size_t block_bytes = 4096;
  int restart_interval = 16;
  int bloom_bits_per_key = 10;
  // zstd level 1 (decision 0084).
  CompressionType compression = CompressionType::kZstd;
  int zstd_level = 1;
};

struct ReadOptions {
  // Scans and compactions set this false so one large read cannot evict every hot block.
  bool fill_cache = true;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_OPTIONS_H_
