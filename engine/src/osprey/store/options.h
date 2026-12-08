#ifndef OSPREY_STORE_OPTIONS_H_
#define OSPREY_STORE_OPTIONS_H_

#include <cstddef>
#include <cstdint>

#include "osprey/store/env.h"
#include "osprey/store/table_format.h"

namespace osprey::store {

class Snapshot;

struct TableOptions {
  // Target uncompressed size of a data block: one page, so a point read fetches about 4 KiB.
  size_t block_bytes = 4096;
  int restart_interval = 16;
  int bloom_bits_per_key = 10;
  // zstd level 1, chosen with bench/compression_benchmark.cc.
  CompressionType compression = CompressionType::kZstd;
  int zstd_level = 1;
};

struct ReadOptions {
  // Scans and compactions set this false so one large read cannot evict every hot block.
  bool fill_cache = true;
  // Read the database as of this snapshot; null reads the latest state.
  const Snapshot* snapshot = nullptr;
};

struct WriteOptions {
  // Waits for fdatasync of the log before returning, so the write survives power loss.
  bool sync = false;
};

struct DbOptions {
  // Required; not owned, and must outlive the database.
  Env* env = nullptr;
  bool create_if_missing = false;
  // A memtable this large becomes immutable and is flushed to level 0.
  size_t write_buffer_bytes = size_t{64} << 20;
  size_t block_cache_bytes = size_t{256} << 20;
  // Each open table holds a file descriptor; Linux's default limit is 1024.
  int max_open_tables = 500;
  // Leveled compaction: level 0 compacts at this many files, writes slow down at the second
  // count and stop at the third, so reads never search more than a dozen overlapping files.
  int l0_compaction_trigger = 4;
  int l0_slowdown_trigger = 8;
  int l0_stop_trigger = 12;
  // Level n of at least 1 targets level1_max_bytes x 10^(n-1).
  uint64_t level1_max_bytes = uint64_t{256} << 20;
  // A compaction output is closed at the first new user key past this size.
  uint64_t max_file_bytes = uint64_t{64} << 20;
  TableOptions table;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_OPTIONS_H_
