#include "osprey/store/bloom.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/log/check.h"
#include "xxhash.h"

namespace osprey::store {
namespace {

constexpr int kMaxProbes = 30;
// Short filters have many false positives, so even a table with one key gets 64 bits.
constexpr size_t kMinBits = 64;

// Double hashing: probe i tests bit (h1 + i * h2) mod bits, so k probes cost one hash.
template <typename Probe>
void ForEachProbe(uint64_t hash, int probes, size_t bits, Probe probe) {
  auto position = static_cast<uint32_t>(hash);
  const auto step = static_cast<uint32_t>(hash >> 32);
  for (int i = 0; i < probes; ++i) {
    if (!probe(position % bits)) {
      return;
    }
    position += step;
  }
}

}  // namespace

uint64_t FilterHash(std::string_view key) { return XXH3_64bits(key.data(), key.size()); }

BloomFilterBuilder::BloomFilterBuilder(int bits_per_key)
    : bits_per_key_(bits_per_key),
      // k = bits_per_key x ln 2 minimises the false-positive rate.
      probes_(std::clamp(static_cast<int>(std::lround(bits_per_key * 0.69)), 1, kMaxProbes)) {
  CHECK_GT(bits_per_key, 0);
}

std::string BloomFilterBuilder::Finish() {
  const size_t bits = std::max(kMinBits, hashes_.size() * static_cast<size_t>(bits_per_key_));
  const size_t bytes = (bits + 7) / 8;
  std::string filter(bytes, '\0');
  for (const uint64_t hash : hashes_) {
    ForEachProbe(hash, probes_, bytes * 8, [&](size_t bit) {
      filter[bit / 8] = static_cast<char>(filter[bit / 8] | (1 << (bit % 8)));
      return true;
    });
  }
  filter.push_back(static_cast<char>(probes_));
  hashes_.clear();
  return filter;
}

bool BloomFilterMayContain(std::string_view filter, std::string_view key) {
  if (filter.size() < 2) {
    return true;
  }
  const int probes = static_cast<unsigned char>(filter.back());
  if (probes < 1 || probes > kMaxProbes) {
    return true;
  }
  const std::string_view array = filter.substr(0, filter.size() - 1);
  bool present = true;
  ForEachProbe(FilterHash(key), probes, array.size() * 8, [&](size_t bit) {
    present = (static_cast<unsigned char>(array[bit / 8]) & (1U << (bit % 8))) != 0;
    return present;
  });
  return present;
}

}  // namespace osprey::store
