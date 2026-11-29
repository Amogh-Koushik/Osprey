#ifndef OSPREY_STORE_BLOOM_H_
#define OSPREY_STORE_BLOOM_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace osprey::store {

// XXH3-64 of `key`, the hash every filter on disk is built with; changing it would make every
// existing filter answer wrongly.
[[nodiscard]] uint64_t FilterHash(std::string_view key);

// Collects user keys and builds one Bloom filter: the bit array, then one byte holding the
// number of probes. Not thread-safe.
class BloomFilterBuilder {
 public:
  explicit BloomFilterBuilder(int bits_per_key);

  void AddKey(std::string_view key) { hashes_.push_back(FilterHash(key)); }
  // Returns the filter and starts a new, empty one.
  [[nodiscard]] std::string Finish();

 private:
  int bits_per_key_;
  int probes_;
  std::vector<uint64_t> hashes_;
};

// False only if `key` was certainly not added. A filter that cannot be read, or that names more
// probes than this code knows, answers true, so a damaged filter costs a read but never a miss.
[[nodiscard]] bool BloomFilterMayContain(std::string_view filter, std::string_view key);

}  // namespace osprey::store

#endif  // OSPREY_STORE_BLOOM_H_
