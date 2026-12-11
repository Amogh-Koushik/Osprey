#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "absl/log/check.h"
#include "osprey/index/postings.h"

namespace {

uint32_t TakeU32(std::string_view& input) {
  uint32_t value = 0;
  const size_t n = std::min(input.size(), sizeof(value));
  std::memcpy(&value, input.data(), n);
  input.remove_prefix(n);
  return value;
}

// Arbitrary bytes as a list: every walk must end within doc_freq steps with strictly increasing
// doc ids, or stop with a status, never crash or read out of bounds.
void DecodeArbitrary(std::string_view input) {
  const uint32_t doc_freq = TakeU32(input) % 5000;
  const uint32_t split = input.empty() ? 0 : TakeU32(input) % (input.size() + 1);
  const std::string_view docs = input.substr(0, split);
  const std::string_view positions = input.substr(split);
  osprey::index::PostingsCursor cursor(docs, positions, doc_freq, 1.0F);
  uint64_t previous = 0;
  bool first = true;
  size_t steps = 0;
  while (cursor.Doc() != osprey::index::kEndDoc) {
    CHECK_LE(++steps, doc_freq);
    CHECK(first || cursor.Doc() > previous);
    CHECK_GE(cursor.Freq(), 1U);
    const auto found = cursor.Positions();
    CHECK(found.empty() || found.size() == cursor.Freq());
    previous = cursor.Doc();
    first = false;
    cursor.Next();
  }
  osprey::index::PostingsCursor seeker(docs, positions, doc_freq, 1.0F);
  for (uint32_t target = 0; seeker.Doc() != osprey::index::kEndDoc; target += 997) {
    seeker.ShallowNextGeq(target + 500);
    seeker.NextGeq(target);
    CHECK(seeker.Doc() >= target);
  }
}

// The same bytes as gaps and frequencies of a valid list: what is written must read back.
void RoundTrip(std::string_view input) {
  std::vector<uint32_t> doc_ids;
  std::vector<uint32_t> freqs;
  std::vector<uint32_t> positions;
  uint32_t doc = 0;
  for (size_t i = 0; i + 1 < input.size() && doc_ids.size() < 2000; i += 2) {
    doc += static_cast<uint8_t>(input[i]) * 37 + 1;
    doc_ids.push_back(doc);
    const uint32_t freq = 1 + static_cast<uint8_t>(input[i + 1]) % 5;
    freqs.push_back(freq);
    for (uint32_t p = 0; p < freq; ++p) {
      positions.push_back(p * 3 + static_cast<uint8_t>(input[i]) % 3);
    }
  }
  if (doc_ids.empty()) {
    return;
  }
  const std::vector<float> block_max(
      osprey::index::BlockCount(static_cast<uint32_t>(doc_ids.size())), 1.0F);
  std::string doc_stream;
  std::string pos_stream;
  osprey::index::AppendPostingsList({.doc_ids = doc_ids,
                                     .freqs = freqs,
                                     .positions = positions,
                                     .block_max_scores = block_max,
                                     .list_max_score = 1.0F},
                                    doc_stream, pos_stream);
  osprey::index::PostingsCursor cursor(doc_stream, pos_stream,
                                       static_cast<uint32_t>(doc_ids.size()), 1.0F);
  for (size_t i = 0; i < doc_ids.size(); ++i, cursor.Next()) {
    CHECK_EQ(cursor.Doc(), doc_ids[i]);
    CHECK_EQ(cursor.Freq(), freqs[i]);
  }
  CHECK_EQ(cursor.Doc(), osprey::index::kEndDoc);
  CHECK(cursor.Status().ok());
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::string_view input(reinterpret_cast<const char*>(data), size);
  DecodeArbitrary(input);
  RoundTrip(input);
  return 0;
}
