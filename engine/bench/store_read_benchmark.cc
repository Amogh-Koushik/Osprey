// Read performance of an existing store, such as one loaded with a corpus tier. First a full scan
// of every key under --prefix (without filling the block cache), timed for entries and bytes per
// second; it also collects the keys. Then the database is closed and reopened, so the block
// cache starts empty, and --gets keys drawn uniformly from the scanned ones are read with Get
// twice: once with the cache cold and once warm. The OS page cache is not dropped (that needs
// root), so "cold" means the store's own cache only. Prints latency percentiles per pass.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <ratio>
#include <string>
#include <utility>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "osprey/store/db.h"
#include "osprey/store/iterator.h"
#include "osprey/store/options.h"
#include "osprey/store/posix_env.h"

ABSL_FLAG(std::string, db, "", "Directory of an existing database.");
ABSL_FLAG(std::string, prefix, "p", "Key prefix to scan and to draw Get keys from.");
ABSL_FLAG(int64_t, gets, 100000, "Random Get operations per pass.");
ABSL_FLAG(int64_t, cache_mb, 256, "Block cache size in MiB.");
ABSL_FLAG(uint64_t, seed, 20261204, "Seed for drawing the Get keys.");

namespace {

using Clock = std::chrono::steady_clock;
using osprey::store::Db;

std::unique_ptr<Db> OpenDb(osprey::store::PosixEnv& env) {
  osprey::store::DbOptions options;
  options.env = &env;
  options.block_cache_bytes = static_cast<size_t>(absl::GetFlag(FLAGS_cache_mb)) << 20;
  absl::StatusOr<std::unique_ptr<Db>> db = Db::Open(options, absl::GetFlag(FLAGS_db));
  CHECK_OK(db.status());
  return *std::move(db);
}

double Seconds(Clock::time_point start) {
  return std::chrono::duration<double>(Clock::now() - start).count();
}

std::vector<std::string> Scan(Db& db, const std::string& prefix) {
  std::vector<std::string> keys;
  uint64_t bytes = 0;
  const auto start = Clock::now();
  const std::unique_ptr<osprey::store::InternalIterator> it = db.NewIterator({.fill_cache = false});
  for (it->Seek(prefix); it->Valid() && it->Key().starts_with(prefix); it->Next()) {
    keys.emplace_back(it->Key());
    bytes += it->Key().size() + it->Value().size();
  }
  CHECK_OK(it->ReadStatus());
  const double seconds = Seconds(start);
  absl::PrintF(
      "scan: %d entries, %.1f MB of keys and values in %.2f s: %.0f entries/s, %.1f MB/s\n",
      keys.size(), static_cast<double>(bytes) / 1e6, seconds,
      static_cast<double>(keys.size()) / seconds, static_cast<double>(bytes) / 1e6 / seconds);
  return keys;
}

double Percentile(const std::vector<double>& sorted, double p) {
  const auto index = static_cast<size_t>(p * static_cast<double>(sorted.size() - 1));
  return sorted[index];
}

void TimeGets(Db& db, const std::vector<std::string>& keys, const std::vector<size_t>& draws,
              const char* name) {
  std::vector<double> micros;
  micros.reserve(draws.size());
  uint64_t bytes = 0;
  const auto start = Clock::now();
  for (const size_t draw : draws) {
    const auto begin = Clock::now();
    absl::StatusOr<std::string> value = db.Get({}, keys[draw]);
    micros.push_back(std::chrono::duration<double, std::micro>(Clock::now() - begin).count());
    CHECK_OK(value.status());
    bytes += value->size();
  }
  const double seconds = Seconds(start);
  std::ranges::sort(micros);
  absl::PrintF(
      "get %-5s %d reads, %.0f reads/s, mean value %.0f bytes; us p50 %.1f p90 %.1f p99 %.1f "
      "p99.9 %.1f max %.1f\n",
      name, draws.size(), static_cast<double>(draws.size()) / seconds,
      static_cast<double>(bytes) / static_cast<double>(draws.size()), Percentile(micros, 0.5),
      Percentile(micros, 0.9), Percentile(micros, 0.99), Percentile(micros, 0.999), micros.back());
}

}  // namespace

int main(int argc, char** argv) {
  absl::ParseCommandLine(argc, argv);
  CHECK(!absl::GetFlag(FLAGS_db).empty()) << "--db is required";
  osprey::store::PosixEnv env;
  std::vector<std::string> keys;
  {
    const std::unique_ptr<Db> db = OpenDb(env);
    keys = Scan(*db, absl::GetFlag(FLAGS_prefix));
  }
  CHECK(!keys.empty()) << "no keys under the prefix";
  std::mt19937_64 random(absl::GetFlag(FLAGS_seed));
  std::uniform_int_distribution<size_t> pick(0, keys.size() - 1);
  std::vector<size_t> draws(static_cast<size_t>(absl::GetFlag(FLAGS_gets)));
  for (size_t& draw : draws) {
    draw = pick(random);
  }
  const std::unique_ptr<Db> db = OpenDb(env);
  TimeGets(*db, keys, draws, "cold");
  TimeGets(*db, keys, draws, "warm");
  return 0;
}
