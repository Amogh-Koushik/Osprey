#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "absl/log/check.h"
#include "osprey/index/dictionary.h"

// Arbitrary bytes split into a dictionary and its index: opening, lookups and a full walk must
// return statuses for damage, never crash, read out of bounds or loop.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  std::string_view input(reinterpret_cast<const char*>(data), size);
  if (input.empty()) {
    return 0;
  }
  const size_t split = static_cast<uint8_t>(input[0]) * input.size() / 256;
  input.remove_prefix(1);
  const std::string dictionary(input.substr(0, std::min(split, input.size())));
  const std::string index(input.substr(std::min(split, input.size())));
  absl::StatusOr<osprey::index::Dictionary> opened =
      osprey::index::Dictionary::Open(dictionary, index);
  if (!opened.ok()) {
    return 0;
  }
  size_t visited = 0;
  std::string previous;
  const absl::Status walk =
      opened->ForEach([&](std::string_view term, const osprey::index::TermInfo&) {
        CHECK_LE(++visited, dictionary.size());
        previous.assign(term);
        return true;
      });
  CHECK(walk.ok() || walk.code() == absl::StatusCode::kDataLoss);
  for (size_t length = 0; length < 40 && length <= input.size(); length += 3) {
    const auto found = opened->Find(input.substr(0, length));
    CHECK(found.ok() || found.status().code() == absl::StatusCode::kDataLoss);
  }
  return 0;
}
