#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "osprey/store/block.h"

namespace {

struct Bytewise {
  int operator()(std::string_view a, std::string_view b) const { return a.compare(b); }
};

// Each step either moves to another entry or ends, so a walk longer than the block is a loop.
template <typename Step>
void Walk(osprey::store::BlockIterator<Bytewise>& it, size_t limit, Step step) {
  size_t steps = 0;
  while (it.Valid()) {
    CHECK_LE(++steps, limit);
    CHECK_LE(it.Key().size() + it.Value().size(), limit);
    step(it);
  }
}

}  // namespace

// Parses arbitrary bytes as a block: no input may crash, read out of bounds or loop.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::string contents(reinterpret_cast<const char*>(data), size);
  absl::StatusOr<osprey::store::Block> block = osprey::store::Block::FromContents(contents);
  if (!block.ok()) {
    return 0;
  }
  osprey::store::BlockIterator<Bytewise> it(&*block, Bytewise{});
  const size_t limit = size + 1;
  it.SeekToFirst();
  Walk(it, limit, [](auto& i) { i.Next(); });
  it.SeekToLast();
  Walk(it, limit, [](auto& i) { i.Prev(); });
  // Seek to prefixes of the input itself, which are likely to share bytes with the keys.
  for (size_t length = 0; length <= size && length < 64; length += 7) {
    it.Seek(std::string_view(contents).substr(0, length));
    if (it.Valid()) {
      CHECK_LE(it.Key().size(), size);
    } else {
      CHECK(it.ReadStatus().ok() || !it.Valid());
    }
  }
  return 0;
}
