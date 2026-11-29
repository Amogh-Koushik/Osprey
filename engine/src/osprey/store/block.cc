#include "osprey/store/block.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/base/coding.h"

namespace osprey::store {

absl::StatusOr<Block> Block::FromContents(std::string contents) {
  if (contents.size() < sizeof(uint32_t)) {
    return absl::DataLossError("block shorter than its restart count");
  }
  const uint32_t num_restarts = DecodeFixed32(contents.data() + contents.size() - sizeof(uint32_t));
  const size_t max_restarts = (contents.size() - sizeof(uint32_t)) / sizeof(uint32_t);
  if (num_restarts > max_restarts) {
    return absl::DataLossError("block restart array larger than the block");
  }
  const auto restart_offset =
      static_cast<uint32_t>(contents.size() - ((num_restarts + 1) * sizeof(uint32_t)));
  return Block(std::move(contents), restart_offset, num_restarts);
}

}  // namespace osprey::store
