#include "osprey/text/analyzer.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "osprey/text/token_folder.h"
#include "utf8proc.h"

namespace osprey::text {
namespace {

using ::testing::ElementsAre;

Analyzer MakeAnalyzer() {
  absl::StatusOr<Analyzer> analyzer = Analyzer::Create();
  EXPECT_TRUE(analyzer.ok()) << analyzer.status();
  return *std::move(analyzer);
}

std::vector<std::string> Terms(std::string_view text) {
  Analyzer analyzer = MakeAnalyzer();
  std::vector<std::string> terms;
  for (const Token& token : analyzer.Analyze(text)) {
    terms.push_back(token.term);
  }
  return terms;
}

constexpr auto kReferenceOptions = static_cast<utf8proc_option_t>(
    UTF8PROC_STABLE | UTF8PROC_COMPAT | UTF8PROC_COMPOSE | UTF8PROC_CASEFOLD | UTF8PROC_STRIPMARK);

struct Utf8procFree {
  void operator()(utf8proc_uint8_t* bytes) const { utf8proc_free(bytes); }
};

// The reference fold: utf8proc's own one-call API with the options the analyzer documents.
std::string ReferenceFold(std::string_view text) {
  utf8proc_uint8_t* folded = nullptr;
  const utf8proc_ssize_t length =
      utf8proc_map(reinterpret_cast<const utf8proc_uint8_t*>(text.data()),
                   static_cast<utf8proc_ssize_t>(text.size()), &folded, kReferenceOptions);
  const std::unique_ptr<utf8proc_uint8_t, Utf8procFree> owner(folded);
  EXPECT_GE(length, 0) << utf8proc_errmsg(length);
  return {reinterpret_cast<const char*>(folded), static_cast<size_t>(length)};
}

TEST(AnalyzerTest, SplitsOnPunctuationAndRecordsOffsetsAndPositions) {
  Analyzer analyzer = MakeAnalyzer();
  EXPECT_THAT(analyzer.Analyze("Hello, World!"),
              ElementsAre(Token{.term = "hello", .begin = 0, .end = 5, .position = 0},
                          Token{.term = "world", .begin = 7, .end = 12, .position = 1}));
}

TEST(AnalyzerTest, HyphensSplitWords) {
  EXPECT_THAT(Terms("state-of-the-art"), ElementsAre("state", "of", "the", "art"));
}

TEST(AnalyzerTest, StemsWithPorter2) {
  EXPECT_THAT(Terms("running connections generously university"),
              ElementsAre("run", "connect", "generous", "universiti"));
}

TEST(AnalyzerTest, DropsATrailingPossessive) {
  EXPECT_THAT(Terms("Darwin's finches"), ElementsAre("darwin", "finch"));
  EXPECT_THAT(Terms("Darwin’s finches"), ElementsAre("darwin", "finch"));
  EXPECT_THAT(Terms("Darwin's"), ElementsAre("darwin"));
}

TEST(AnalyzerTest, KeepsAnSAfterAnApostropheThatDoesNotFollowAWord) {
  EXPECT_THAT(Terms("rock 's music"), ElementsAre("rock", "s", "music"));
}

TEST(AnalyzerTest, KeepsAWordStartingWithSAfterAnApostrophe) {
  EXPECT_THAT(Terms("rock'stars"), ElementsAre("rock", "star"));
}

TEST(AnalyzerTest, SplitsContractions) { EXPECT_THAT(Terms("don't"), ElementsAre("don", "t")); }

TEST(AnalyzerTest, OffsetsPointAtTheOriginalBytesOfAccentedText) {
  Analyzer analyzer = MakeAnalyzer();
  // "é" is two bytes, so "Café" spans bytes 0 to 5.
  EXPECT_THAT(analyzer.Analyze("Café crème"),
              ElementsAre(Token{.term = "cafe", .begin = 0, .end = 5, .position = 0},
                          Token{.term = "creme", .begin = 6, .end = 12, .position = 1}));
}

TEST(AnalyzerTest, CombiningMarksStayInTheirWordAndAreStripped) {
  Analyzer analyzer = MakeAnalyzer();
  // "e" followed by U+0301 COMBINING ACUTE ACCENT, two bytes.
  EXPECT_THAT(analyzer.Analyze("café noir"),
              ElementsAre(Token{.term = "cafe", .begin = 0, .end = 6, .position = 0},
                          Token{.term = "noir", .begin = 7, .end = 11, .position = 1}));
}

TEST(AnalyzerTest, ACombiningMarkWithoutABaseLetterSeparates) {
  Analyzer analyzer = MakeAnalyzer();
  EXPECT_THAT(analyzer.Analyze("́kite"),
              ElementsAre(Token{.term = "kite", .begin = 2, .end = 6, .position = 0}));
}

TEST(AnalyzerTest, EmojiSeparateWords) {
  EXPECT_THAT(Terms("red\U0001F98Afox"), ElementsAre("red", "fox"));
}

TEST(AnalyzerTest, RightToLeftLettersFormTokens) {
  EXPECT_THAT(Terms("שלום world"), ElementsAre("שלום", "world"));
}

TEST(AnalyzerTest, FullWidthFormsFoldToAscii) {
  Analyzer analyzer = MakeAnalyzer();
  // Each full-width character is three bytes.
  EXPECT_THAT(analyzer.Analyze("ＡＢＣ１２"),
              ElementsAre(Token{.term = "abc12", .begin = 0, .end = 15, .position = 0}));
}

TEST(AnalyzerTest, InvalidBytesSeparateTokens) {
  Analyzer analyzer = MakeAnalyzer();
  EXPECT_THAT(analyzer.Analyze("ab\xff"
                               "cd"),
              ElementsAre(Token{.term = "ab", .begin = 0, .end = 2, .position = 0},
                          Token{.term = "cd", .begin = 3, .end = 5, .position = 1}));
}

TEST(AnalyzerTest, AStrayContinuationByteSeparatesTokens) {
  Analyzer analyzer = MakeAnalyzer();
  // Found by the fuzzer: 0xAE continues no sequence, so it is invalid and reads as U+FFFD.
  EXPECT_THAT(analyzer.Analyze("cr\xae"
                               "e"),
              ElementsAre(Token{.term = "cr", .begin = 0, .end = 2, .position = 0},
                          Token{.term = "e", .begin = 3, .end = 4, .position = 1}));
}

TEST(AnalyzerTest, ATruncatedSequenceAtTheEndIsIgnored) {
  EXPECT_THAT(Terms("abc\xe2\x82"), ElementsAre("abc"));
}

TEST(AnalyzerTest, TruncatesLongTermsToSixtyFourBytesOnACodePointBoundary) {
  Analyzer analyzer = MakeAnalyzer();
  std::string word;
  for (int i = 0; i < 40; ++i) {
    word += "ж";  // CYRILLIC SMALL LETTER ZHE, two bytes
  }
  const std::vector<Token> tokens = analyzer.Analyze(word);
  ASSERT_EQ(tokens.size(), 1U);
  EXPECT_EQ(tokens[0].term.size(), kMaxTermBytes);
  EXPECT_EQ(tokens[0].term, word.substr(0, kMaxTermBytes));
  EXPECT_EQ(tokens[0].end, word.size());
}

TEST(AnalyzerTest, EmptyAndSeparatorOnlyTextHasNoTokens) {
  EXPECT_THAT(Terms(""), ElementsAre());
  EXPECT_THAT(Terms(" -- \U0001F600 !"), ElementsAre());
}

TEST(AnalyzerTest, RecognisesStopwordsInTheirAnalyzedForm) {
  const Analyzer analyzer = MakeAnalyzer();
  EXPECT_TRUE(analyzer.IsStopword("the"));
  EXPECT_TRUE(analyzer.IsStopword("was"));
  EXPECT_TRUE(analyzer.IsStopword("into"));
  EXPECT_FALSE(analyzer.IsStopword("kite"));
  EXPECT_FALSE(analyzer.IsStopword("who"));
}

TEST(AnalyzerTest, OffsetsIncreaseStayInBoundsAndLandOnCodePointBoundaries) {
  const uint64_t seed = std::random_device{}();
  SCOPED_TRACE(testing::Message() << "seed " << seed);
  std::mt19937_64 random(seed);
  const std::vector<std::string> pieces = {"a", "Z",    "7",        " ", "-",  "'",
                                           "s", "é",    "ß",        "́",  "Ａ", "\U0001F98A",
                                           "א", "\xff", "\xe2\x82", "ж", "."};
  Analyzer analyzer = MakeAnalyzer();
  for (int trial = 0; trial < 2000; ++trial) {
    std::string text;
    const int length = static_cast<int>(random() % 40);
    for (int i = 0; i < length; ++i) {
      text += pieces[random() % pieces.size()];
    }
    uint32_t previous_end = 0;
    uint32_t expected_position = 0;
    for (const Token& token : analyzer.Analyze(text)) {
      ASSERT_LT(token.begin, token.end) << text;
      ASSERT_LE(token.end, text.size()) << text;
      ASSERT_GE(token.begin, previous_end) << text;
      ASSERT_FALSE(token.term.empty()) << text;
      ASSERT_LE(token.term.size(), kMaxTermBytes) << text;
      ASSERT_EQ(token.position, expected_position) << text;
      // A token's bytes decode completely, so both ends sit on code point boundaries.
      const std::string_view piece(text.data() + token.begin, token.end - token.begin);
      utf8proc_int32_t code_point = 0;
      for (size_t i = 0; i < piece.size();) {
        const utf8proc_ssize_t step =
            utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(piece.data() + i),
                             static_cast<utf8proc_ssize_t>(piece.size() - i), &code_point);
        ASSERT_GT(step, 0) << text;
        i += static_cast<size_t>(step);
      }
      previous_end = token.end;
      ++expected_position;
    }
  }
}

TEST(TokenFolderTest, MatchesTheReferenceFoldOnNamedCases) {
  TokenFolder folder;
  for (const std::string_view text :
       {"Café", "Straße", "ﬁ", "²", "İstanbul", "ΣΟΦΙΑ", "مرحبا", "ＡＢＣ", "café", "MiXeD123"}) {
    EXPECT_EQ(folder.Fold(text), ReferenceFold(text)) << text;
  }
}

TEST(TokenFolderTest, FoldsTheDocumentedExamples) {
  TokenFolder folder;
  EXPECT_EQ(folder.Fold("Café"), "cafe");
  EXPECT_EQ(folder.Fold("Straße"), "strasse");
  EXPECT_EQ(folder.Fold("ﬁ"), "fi");
  EXPECT_EQ(folder.Fold("²"), "2");
  EXPECT_EQ(folder.Fold("İstanbul"), "istanbul");
}

TEST(TokenFolderTest, AsciiFastPathMatchesTheReferenceFold) {
  const uint64_t seed = std::random_device{}();
  SCOPED_TRACE(testing::Message() << "seed " << seed);
  std::mt19937_64 random(seed);
  constexpr std::string_view kAlphabet =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
  TokenFolder folder;
  for (int trial = 0; trial < 5000; ++trial) {
    std::string text(1 + (random() % 20), ' ');
    for (char& c : text) {
      c = kAlphabet[random() % kAlphabet.size()];
    }
    ASSERT_EQ(folder.Fold(text), ReferenceFold(text)) << text;
  }
}

TEST(TokenFolderTest, MatchesTheReferenceFoldOnRandomUnicodeWords) {
  const uint64_t seed = std::random_device{}();
  SCOPED_TRACE(testing::Message() << "seed " << seed);
  std::mt19937_64 random(seed);
  const std::vector<std::string> letters = {"a", "Q", "é", "ß", "́",  "Ａ", "İ", "Σ",
                                            "ж", "א", "ﬁ", "²", "ẞ", "Ⅰ",  "9"};
  TokenFolder folder;
  for (int trial = 0; trial < 5000; ++trial) {
    std::string text;
    const int length = 1 + static_cast<int>(random() % 12);
    for (int i = 0; i < length; ++i) {
      text += letters[random() % letters.size()];
    }
    ASSERT_EQ(folder.Fold(text), ReferenceFold(text)) << text;
  }
}

TEST(TokenFolderTest, FoldingIsIdempotent) {
  TokenFolder folder;
  for (const std::string_view text : {"Café", "Straße", "ﬁ", "İstanbul", "ΣΟΦΙΑ", "Ⅰ"}) {
    const std::string once(folder.Fold(text));
    EXPECT_EQ(folder.Fold(once), once) << text;
  }
}

}  // namespace
}  // namespace osprey::text
