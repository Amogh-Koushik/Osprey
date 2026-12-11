#include "osprey/index/bm25.h"

#include <cmath>
#include <cstdint>

#include "gtest/gtest.h"

namespace osprey::index {
namespace {

TEST(NormsTest, LengthsBelow128AreExact) {
  for (uint32_t length = 0; length < 128; ++length) {
    EXPECT_EQ(DecodeNorm(EncodeNorm(length)), length);
  }
}

TEST(NormsTest, LongerLengthsRoundDownByLessThanOneSixteenth) {
  for (uint32_t length = 128; length < 40'000; ++length) {
    const uint32_t decoded = DecodeNorm(EncodeNorm(length));
    ASSERT_LE(decoded, length);
    if (length < 32'768) {
      ASSERT_GT(static_cast<double>(decoded), static_cast<double>(length) * (1.0 - 1.0 / 16.0))
          << length;
    }
  }
}

TEST(NormsTest, EncodingIsMonotoneAndSaturates) {
  uint8_t previous = 0;
  for (uint32_t length = 0; length < 100'000; ++length) {
    const uint8_t code = EncodeNorm(length);
    ASSERT_GE(code, previous) << length;
    previous = code;
  }
  EXPECT_EQ(EncodeNorm(0xffffffff), 255);
  EXPECT_EQ(DecodeNorm(255), 31U << 10);
}

TEST(NormsTest, EveryCodeDecodesToALengthThatEncodesBackToIt) {
  for (int code = 0; code < 256; ++code) {
    EXPECT_EQ(EncodeNorm(DecodeNorm(static_cast<uint8_t>(code))), code);
  }
}

double ReferenceBm25(double tf, double df, double docs, double length, double average_length,
                     double k1, double b) {
  const double idf = std::log(1.0 + ((docs - df + 0.5) / (df + 0.5)));
  return idf * tf * (k1 + 1) / (tf + k1 * (1 - b + b * length / average_length));
}

TEST(Bm25Test, MatchesTheFormulaInDoublePrecision) {
  const Bm25Params params{.k1 = 0.9F, .b = 0.4F};
  const Bm25 bm25(params, 1'000'000, 105.3);
  for (const uint32_t df : {1U, 10U, 5'000U, 999'999U}) {
    const TermScorer scorer = bm25.ForTerm(df);
    for (const uint32_t tf : {1U, 2U, 7U, 300U}) {
      for (const uint32_t length : {1U, 50U, 127U, 128U, 1'000U}) {
        const uint8_t norm = EncodeNorm(length);
        const double expected = ReferenceBm25(tf, df, 1'000'000, DecodeNorm(norm), 105.3, 0.9, 0.4);
        EXPECT_NEAR(scorer.Score(tf, norm), expected, (1e-5 * expected) + 1e-7)
            << "df " << df << " tf " << tf << " length " << length;
      }
    }
  }
}

TEST(Bm25Test, IdfIsPositiveEvenForATermInEveryDocument) {
  const Bm25 bm25({.k1 = 0.9F, .b = 0.4F}, 100, 50);
  EXPECT_GT(bm25.ForTerm(100).Score(1, EncodeNorm(50)), 0);
}

// Block maxima rely on these two directions: more occurrences never lower a score, and a
// longer document never raises it.
TEST(Bm25Test, ScoreRisesWithFrequencyAndFallsWithLength) {
  const Bm25 bm25({.k1 = 1.2F, .b = 0.75F}, 10'000, 80);
  const TermScorer scorer = bm25.ForTerm(37);
  for (uint32_t tf = 1; tf < 50; ++tf) {
    for (int norm = 0; norm < 255; ++norm) {
      const auto code = static_cast<uint8_t>(norm);
      ASSERT_LE(scorer.Score(tf, code), scorer.Score(tf + 1, code));
      ASSERT_GE(scorer.Score(tf, code), scorer.Score(tf, static_cast<uint8_t>(code + 1)));
    }
  }
}

}  // namespace
}  // namespace osprey::index
