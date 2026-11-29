#ifndef OSPREY_STORE_BLOCK_BUILDER_H_
#define OSPREY_STORE_BLOCK_BUILDER_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace osprey::store {

// Builds a sorted block: each entry is varint(shared prefix length), varint(unshared length),
// varint(value length), the unshared key bytes and the value. Every `restart_interval` entries the
// key is stored whole, and the offsets of those restart points end the block (fixed32 each, then
// their count), so a reader can binary search them. Keys must be added in increasing order.
class BlockBuilder {
 public:
  explicit BlockBuilder(int restart_interval);

  void Add(std::string_view key, std::string_view value);
  // Appends the restart array; the view is valid until Reset or destruction.
  std::string_view Finish();
  void Reset();

  [[nodiscard]] size_t CurrentSizeEstimate() const;
  [[nodiscard]] bool Empty() const { return buffer_.empty(); }

 private:
  int restart_interval_;
  std::string buffer_;
  std::vector<uint32_t> restarts_{0};
  int since_restart_ = 0;
  std::string last_key_;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_BLOCK_BUILDER_H_
