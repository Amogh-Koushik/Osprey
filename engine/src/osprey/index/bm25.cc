#include "osprey/index/bm25.h"

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace osprey::index {
namespace {

constexpr uint32_t kExactBelow = 128;
constexpr uint32_t kStepsPerDoubling = 16;
// The first inexact doubling starts at 2^7; with 128 codes left there are 8 doublings.
constexpr int kFirstDoubling = 7;
constexpr uint32_t kSaturatedAt = uint32_t{1} << (kFirstDoubling + 8);

}  // namespace

uint8_t EncodeNorm(uint32_t length) {
  if (length < kExactBelow) {
    return static_cast<uint8_t>(length);
  }
  if (length >= kSaturatedAt) {
    return 255;
  }
  const int doubling = std::bit_width(length) - 1 - kFirstDoubling;
  // The top five bits of the length: a leading one and four bits choosing one of 16 steps.
  const uint32_t steps = (length >> (doubling + 3)) - kStepsPerDoubling;
  return static_cast<uint8_t>(kExactBelow + (static_cast<uint32_t>(doubling) * kStepsPerDoubling) +
                              steps);
}

uint32_t DecodeNorm(uint8_t code) {
  if (code < kExactBelow) {
    return code;
  }
  const uint32_t offset = code - kExactBelow;
  const uint32_t doubling = offset / kStepsPerDoubling;
  return (kStepsPerDoubling + offset % kStepsPerDoubling) << (doubling + 3);
}

Bm25::Bm25(Bm25Params params, uint64_t documents, double average_length)
    : params_(params), documents_(documents) {
  const double k1 = params.k1;
  const double b = params.b;
  for (int code = 0; code < 256; ++code) {
    const double length = DecodeNorm(static_cast<uint8_t>(code));
    length_factors_[static_cast<size_t>(code)] =
        static_cast<float>(k1 * (1 - b + b * length / average_length));
  }
}

TermScorer Bm25::ForTerm(uint64_t doc_freq) const {
  // The "+ 1" inside the logarithm keeps IDF positive for terms in more than half the documents.
  const auto docs = static_cast<double>(documents_);
  const auto df = static_cast<double>(doc_freq);
  const double idf = std::log1p((docs - df + 0.5) / (df + 0.5));
  return {static_cast<float>(idf * (params_.k1 + 1.0)), &length_factors_};
}

}  // namespace osprey::index
