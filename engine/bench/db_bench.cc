#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/log/check.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "store.h"

ABSL_FLAG(std::string, db, "", "Directory for the benchmark databases; must not exist yet.");
ABSL_FLAG(std::string, engine, "osprey", "Engine to measure: osprey, or leveldb where linked.");
ABSL_FLAG(std::string, benchmarks,
          "fillseq,fillsync,fillrandom,overwrite,readrandom,readseq,seekrandom",
          "Benchmarks to run, in order.");
ABSL_FLAG(int64_t, num, 1000000, "Entries written by each fill benchmark.");
ABSL_FLAG(int64_t, reads, 200000, "Operations for readrandom and seekrandom.");
ABSL_FLAG(int64_t, value_size, 100, "Bytes per value.");
ABSL_FLAG(int64_t, cache_mb, 256, "Block cache size in MiB.");
ABSL_FLAG(int64_t, sync_writes, 10000, "Writes in fillsync, each one synced.");
ABSL_FLAG(bool, compress, true, "Compress blocks (zstd for Osprey, snappy for LevelDB).");

namespace osprey::bench {
namespace {

constexpr int kKeyBytes = 16;

std::string Key(uint64_t i) { return absl::StrFormat("%016d", i); }

// Values compress to about half their size, the ratio LevelDB's db_bench aims for: a random
// half, then the same half again.
class ValueSource {
 public:
  explicit ValueSource(size_t size) : size_(size) {
    std::mt19937_64 random(301);
    const size_t pool = (size_t{1} << 20) + size;
    std::string half;
    while (data_.size() < pool) {
      half.clear();
      for (size_t i = 0; i < 50; ++i) {
        half.push_back(static_cast<char>(' ' + (random() % 95)));
      }
      data_ += half;
      data_ += half;
    }
  }
  std::string_view Next() {
    if (position_ + size_ > data_.size()) {
      position_ = 0;
    }
    const std::string_view value = std::string_view(data_).substr(position_, size_);
    position_ += size_;
    return value;
  }

 private:
  size_t size_;
  std::string data_;
  size_t position_ = 0;
};

struct Result {
  std::string name;
  int64_t ops = 0;
  double seconds = 0;
  uint64_t user_bytes = 0;
  std::vector<double> latencies_us;
  int64_t stall_us = 0;
  uint64_t bytes_read = 0;
};

double Percentile(std::vector<double>& values, double p) {
  if (values.empty()) {
    return 0;
  }
  const size_t index = std::min(values.size() - 1, static_cast<size_t>(p * values.size()));
  std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(index),
                   values.end());
  return values[index];
}

void Report(Result& result) {
  const double us_per_op = result.seconds * 1e6 / static_cast<double>(result.ops);
  const double mb_per_s = static_cast<double>(result.user_bytes) / 1048576.0 / result.seconds;
  const double p50 = Percentile(result.latencies_us, 0.50);
  const double p99 = Percentile(result.latencies_us, 0.99);
  const double p999 = Percentile(result.latencies_us, 0.999);
  const std::string stall =
      result.stall_us < 0 ? "     n/a"
                          : absl::StrFormat("%8.3f", static_cast<double>(result.stall_us) / 1e6);
  std::printf(
      "%-11s : %9.3f us/op %10.0f ops/s %8.1f MB/s  p50 %7.2f p99 %8.2f p99.9 %9.2f us  "
      "stall %s s  read %7.1f B/op\n",
      result.name.c_str(), us_per_op, static_cast<double>(result.ops) / result.seconds, mb_per_s,
      p50, p99, p999, stall.c_str(),
      static_cast<double>(result.bytes_read) / static_cast<double>(result.ops));
}

uint64_t DirectoryBytes(const std::string& dir) {
  uint64_t total = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    std::error_code error;
    const uint64_t size = entry.file_size(error);
    total += error ? 0 : size;
  }
  return total;
}

class Bench {
 public:
  Bench(StoreFactory open, std::string root, int64_t num, int64_t reads, size_t value_size,
        size_t cache_bytes)
      : open_(std::move(open)),
        root_(std::move(root)),
        num_(num),
        reads_(reads),
        value_size_(value_size),
        cache_bytes_(cache_bytes) {}

  void Run(std::string_view name) {
    if (name == "fillseq") {
      Fresh("fillseq");
      Fill(std::string(name), num_, /*seed=*/0, /*sync=*/false);
    } else if (name == "fillsync") {
      Fresh("fillsync");
      Fill(std::string(name), absl::GetFlag(FLAGS_sync_writes), /*seed=*/301, /*sync=*/true);
    } else if (name == "fillrandom") {
      Fresh("random");
      Fill(std::string(name), num_, /*seed=*/302, /*sync=*/false);
    } else if (name == "overwrite") {
      // Its own seed, so it overwrites keys spread over the whole range, not fillrandom's again.
      Fill(std::string(name), num_, /*seed=*/305, /*sync=*/false);
    } else if (name == "readrandom") {
      ReadRandom();
    } else if (name == "readseq") {
      ReadSeq();
    } else if (name == "seekrandom") {
      SeekRandom();
    } else {
      std::fprintf(stderr, "unknown benchmark %s\n", std::string(name).c_str());
      std::exit(2);
    }
  }

 private:
  void Fresh(const std::string& suffix) {
    store_.reset();
    dir_ = root_ + "/" + suffix;
    store_ = open_(dir_, cache_bytes_, absl::GetFlag(FLAGS_compress));
    user_bytes_written_ = 0;
    live_keys_ = 0;
  }

  // Amplification of the current database once its background work has finished.
  void ReportShape() {
    store_->Settle();
    const uint64_t written = store_->BytesWritten();
    const uint64_t on_disk = DirectoryBytes(dir_);
    const uint64_t live = live_keys_ * (kKeyBytes + value_size_);
    std::printf(
        "shape       : write amp %.2f (%.1f MB written for %.1f MB of writes)  space amp %.2f "
        "(%.1f MB on disk for %.1f MB live)\n",
        static_cast<double>(written) / static_cast<double>(user_bytes_written_),
        static_cast<double>(written) / 1048576.0,
        static_cast<double>(user_bytes_written_) / 1048576.0,
        static_cast<double>(on_disk) / static_cast<double>(live),
        static_cast<double>(on_disk) / 1048576.0, static_cast<double>(live) / 1048576.0);
    std::printf("levels      :%s\n", store_->Levels().c_str());
  }

  template <typename Op>
  Result Time(std::string name, int64_t ops, Op op) {
    Result result;
    result.name = std::move(name);
    result.ops = ops;
    result.latencies_us.reserve(static_cast<size_t>(ops));
    const int64_t stall_before = store_->StallMicros();
    const uint64_t read_before = store_->BytesRead();
    const auto start = std::chrono::steady_clock::now();
    for (int64_t i = 0; i < ops; ++i) {
      const auto begin = std::chrono::steady_clock::now();
      result.user_bytes += op(i);
      result.latencies_us.push_back(
          std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin)
              .count());
    }
    result.seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    result.stall_us = stall_before < 0 ? -1 : store_->StallMicros() - stall_before;
    result.bytes_read = store_->BytesRead() - read_before;
    return result;
  }

  // Seed 0 writes keys in order; any other seed writes random keys from that sequence.
  void Fill(std::string name, int64_t ops, uint64_t seed, bool sync) {
    const bool random_order = seed != 0;
    ValueSource values(value_size_);
    std::mt19937_64 random(seed);
    Result result = Time(std::move(name), ops, [&](int64_t i) -> uint64_t {
      const uint64_t k =
          random_order ? random() % static_cast<uint64_t>(num_) : static_cast<uint64_t>(i);
      store_->Put(Key(k), values.Next(), sync);
      return kKeyBytes + value_size_;
    });
    user_bytes_written_ += result.user_bytes;
    // Random fills leave some keys unwritten; a scan counts the live ones exactly.
    live_keys_ = CountLive();
    Report(result);
    ReportShape();
  }

  uint64_t CountLive() {
    const std::unique_ptr<Cursor> it = store_->NewCursor(/*fill_cache=*/false);
    uint64_t count = 0;
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      ++count;
    }
    return count;
  }

  void ReadRandom() {
    std::mt19937_64 random(303);
    uint64_t found = 0;
    Result result = Time("readrandom", reads_, [&](int64_t) -> uint64_t {
      const size_t bytes = store_->Get(Key(random() % static_cast<uint64_t>(num_)));
      found += bytes > 0 ? 1 : 0;
      return bytes;
    });
    Report(result);
    std::printf("readrandom  : %lu of %ld keys found\n", static_cast<unsigned long>(found),
                static_cast<long>(reads_));
  }

  void ReadSeq() {
    const std::unique_ptr<Cursor> it = store_->NewCursor(/*fill_cache=*/false);
    it->SeekToFirst();
    Result result = Time("readseq", static_cast<int64_t>(live_keys_), [&](int64_t) -> uint64_t {
      CHECK(it->Valid());
      const uint64_t bytes = it->EntryBytes();
      it->Next();
      return bytes;
    });
    Report(result);
  }

  void SeekRandom() {
    std::mt19937_64 random(304);
    const std::unique_ptr<Cursor> it = store_->NewCursor(/*fill_cache=*/true);
    Result result = Time("seekrandom", reads_, [&](int64_t) -> uint64_t {
      it->Seek(Key(random() % static_cast<uint64_t>(num_)));
      return it->Valid() ? it->EntryBytes() : 0;
    });
    Report(result);
  }

  StoreFactory open_;
  std::string root_;
  int64_t num_;
  int64_t reads_;
  size_t value_size_;
  size_t cache_bytes_;
  std::string dir_;
  std::unique_ptr<Store> store_;
  uint64_t user_bytes_written_ = 0;
  uint64_t live_keys_ = 0;
};

}  // namespace
}  // namespace osprey::bench

int main(int argc, char** argv) {
  absl::ParseCommandLine(argc, argv);
  const std::string root = absl::GetFlag(FLAGS_db);
  const std::string engine = absl::GetFlag(FLAGS_engine);
  const std::map<std::string, osprey::bench::StoreFactory> engines = osprey::bench::Engines();
  auto factory = engines.find(engine);
  if (root.empty() || factory == engines.end()) {
    std::fprintf(stderr, "--db is required and --engine must be one this binary links\n");
    return 2;
  }
  std::error_code error;
  if (!std::filesystem::create_directories(root, error) || error) {
    std::fprintf(stderr, "%s already exists or cannot be created; give a new directory\n",
                 root.c_str());
    return 2;
  }
  std::printf("engine %s, values %ld bytes, %ld entries, cache %ld MiB\n", engine.c_str(),
              static_cast<long>(absl::GetFlag(FLAGS_value_size)),
              static_cast<long>(absl::GetFlag(FLAGS_num)),
              static_cast<long>(absl::GetFlag(FLAGS_cache_mb)));
  osprey::bench::Bench bench(factory->second, root, absl::GetFlag(FLAGS_num),
                             absl::GetFlag(FLAGS_reads),
                             static_cast<size_t>(absl::GetFlag(FLAGS_value_size)),
                             static_cast<size_t>(absl::GetFlag(FLAGS_cache_mb)) << 20);
  for (const std::string_view name : absl::StrSplit(absl::GetFlag(FLAGS_benchmarks), ',')) {
    bench.Run(name);
  }
  return 0;
}
