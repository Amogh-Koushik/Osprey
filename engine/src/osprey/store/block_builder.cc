#include "osprey/store/block_builder.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/log/check.h"
#include "osprey/base/coding.h"
#include "osprey/base/varint.h"

namespace osprey::store {

BlockBuilder::BlockBuilder(int restart_interval) : restart_interval_(restart_interval) {
  CHECK_GE(restart_interval, 1);
}

void BlockBuilder::Add(std::string_view key, std::string_view value) {
  size_t shared = 0;
  if (since_restart_ < restart_interval_) {
    const size_t limit = std::min(last_key_.size(), key.size());
    while (shared < limit && last_key_[shared] == key[shared]) {
      ++shared;
    }
  } else {
    restarts_.push_back(static_cast<uint32_t>(buffer_.size()));
    since_restart_ = 0;
  }
  AppendVarint64(shared, buffer_);
  AppendVarint64(key.size() - shared, buffer_);
  AppendVarint64(value.size(), buffer_);
  buffer_.append(key.substr(shared));
  buffer_.append(value);
  last_key_.assign(key);
  ++since_restart_;
}

std::string_view BlockBuilder::Finish() {
  for (const uint32_t restart : restarts_) {
    AppendFixed32(restart, buffer_);
  }
  AppendFixed32(static_cast<uint32_t>(restarts_.size()), buffer_);
  return buffer_;
}

void BlockBuilder::Reset() {
  buffer_.clear();
  restarts_.assign(1, 0);
  since_restart_ = 0;
  last_key_.clear();
}

size_t BlockBuilder::CurrentSizeEstimate() const {
  return buffer_.size() + ((restarts_.size() + 1) * sizeof(uint32_t));
}

}  // namespace osprey::store
