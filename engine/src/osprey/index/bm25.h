#ifndef OSPREY_INDEX_BM25_H_
#define OSPREY_INDEX_BM25_H_

#include <array>
#include <cstdint>

namespace osprey::index {

// A field length in one byte: exact below 128 tokens, then 16 steps per doubling, rounded down,
// saturating at 31,744. Passages are about 100 tokens, so nearly all are stored exactly.
uint8_t EncodeNorm(uint32_t length);
uint32_t DecodeNorm(uint8_t code);

struct Bm25Params {
  float k1 = 0.9F;
  float b = 0.4F;
};

// Scores one term: idf * tf * (k1 + 1) / (tf + length_factor[norm]). Holds a pointer to the
// length factors of the Bm25 that made it, which must outlive it. Cheap to copy.
class TermScorer {
 public:
  TermScorer(float weight, const std::array<float, 256>* length_factors)
      : weight_(weight), length_factors_(length_factors) {}

  [[nodiscard]] float Score(uint32_t tf, uint8_t norm) const {
    const auto frequency = static_cast<float>(tf);
    return weight_ * frequency / (frequency + (*length_factors_)[norm]);
  }

 private:
  float weight_;
  const std::array<float, 256>* length_factors_;
};

// BM25 with collection-wide statistics, so scores from different shards are comparable.
// Precomputes k1 * (1 - b + b * length / average_length) for all 256 norm codes. Immutable and
// thread-safe after construction.
class Bm25 {
 public:
  Bm25(Bm25Params params, uint64_t documents, double average_length);

  [[nodiscard]] TermScorer ForTerm(uint64_t doc_freq) const;
  [[nodiscard]] const Bm25Params& Params() const { return params_; }

 private:
  Bm25Params params_;
  uint64_t documents_;
  std::array<float, 256> length_factors_{};
};

}  // namespace osprey::index

#endif  // OSPREY_INDEX_BM25_H_
