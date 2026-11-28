#ifndef OSPREY_TEXT_ANALYZER_H_
#define OSPREY_TEXT_ANALYZER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "osprey/text/token_folder.h"

struct sb_stemmer;

namespace osprey::text {

// Stored in every index segment; a shard refuses segments built with another version. Raise it
// for any change that could alter a term for some input, including a new utf8proc or libstemmer
// release, since their Unicode tables and stemming rules are part of the result.
inline constexpr uint32_t kAnalyzerVersion = 1;

// Longer terms are cut at a code point boundary; they are almost always noise such as hashes.
inline constexpr size_t kMaxTermBytes = 64;

struct Token {
  std::string term;
  // Byte range of the token in the original text, for highlighting.
  uint32_t begin = 0;
  uint32_t end = 0;
  // Index of the token among the tokens of the text, for phrase queries.
  uint32_t position = 0;

  friend bool operator==(const Token&, const Token&) = default;

  template <typename Sink>
  friend void AbslStringify(Sink& sink, const Token& token) {
    absl::Format(&sink, "{%s [%d, %d) #%d}", token.term, token.begin, token.end, token.position);
  }
};

// Turns UTF-8 text into index terms: tokenizes into runs of letters and digits, folds them
// (TokenFolder), stems them with Snowball English and truncates them to kMaxTermBytes. The same
// analyzer runs at index time and query time, so both see identical terms.
//
// Owns a libstemmer stemmer, which keeps its output in an internal buffer between calls, so an
// Analyzer is not thread-safe: give each thread its own. Movable, not copyable.
class Analyzer {
 public:
  [[nodiscard]] static absl::StatusOr<Analyzer> Create();

  Analyzer(Analyzer&&) noexcept = default;
  Analyzer& operator=(Analyzer&&) noexcept = default;
  Analyzer(const Analyzer&) = delete;
  Analyzer& operator=(const Analyzer&) = delete;
  ~Analyzer() = default;

  // Invalid UTF-8 is read as U+FFFD, which separates tokens. `text` must be shorter than 4 GiB.
  std::vector<Token> Analyze(std::string_view text);

  // Whether an analyzed term is a stopword, which ranked disjunctive queries drop.
  [[nodiscard]] bool IsStopword(std::string_view term) const;

 private:
  struct StemmerDeleter {
    void operator()(sb_stemmer* stemmer) const;
  };
  using StemmerPtr = std::unique_ptr<sb_stemmer, StemmerDeleter>;

  explicit Analyzer(StemmerPtr stemmer);

  void AppendToken(std::string_view text, size_t begin, size_t end, std::vector<Token>& tokens);

  StemmerPtr stemmer_;
  TokenFolder folder_;
  absl::flat_hash_set<std::string> stopwords_;
};

}  // namespace osprey::text

#endif  // OSPREY_TEXT_ANALYZER_H_
