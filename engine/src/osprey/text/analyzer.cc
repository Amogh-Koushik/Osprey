#include "osprey/text/analyzer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "libstemmer.h"
#include "utf8proc.h"

namespace osprey::text {
namespace {

constexpr utf8proc_int32_t kReplacementCharacter = 0xFFFD;
constexpr utf8proc_int32_t kRightSingleQuotationMark = 0x2019;

// Lucene's English default; see the stopword decision for why the list is this short.
constexpr std::array<std::string_view, 33> kStopwords = {
    "a",   "an",    "and",  "are",   "as",    "at",   "be",   "but", "by",  "for",  "if",
    "in",  "into",  "is",   "it",    "no",    "not",  "of",   "on",  "or",  "such", "that",
    "the", "their", "then", "there", "these", "they", "this", "to",  "was", "will", "with"};

enum class CharClass : uint8_t { kWord, kMark, kSeparator };

struct CodePoint {
  utf8proc_int32_t value;
  size_t length;
};

CodePoint DecodeAt(std::string_view text, size_t offset) {
  const auto first = static_cast<unsigned char>(text[offset]);
  if (first < 0x80) {
    return {.value = first, .length = 1};
  }
  utf8proc_int32_t value = 0;
  const utf8proc_ssize_t length =
      utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(text.data() + offset),
                       static_cast<utf8proc_ssize_t>(text.size() - offset), &value);
  // An invalid or truncated sequence consumes one byte, so decoding resynchronises at the next.
  if (length < 0) {
    return {.value = kReplacementCharacter, .length = 1};
  }
  return {.value = value, .length = static_cast<size_t>(length)};
}

bool IsAsciiAlphanumeric(utf8proc_int32_t c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

CharClass Classify(utf8proc_int32_t c) {
  if (c < 0x80) {
    return IsAsciiAlphanumeric(c) ? CharClass::kWord : CharClass::kSeparator;
  }
  switch (utf8proc_category(c)) {
    case UTF8PROC_CATEGORY_LU:
    case UTF8PROC_CATEGORY_LL:
    case UTF8PROC_CATEGORY_LT:
    case UTF8PROC_CATEGORY_LM:
    case UTF8PROC_CATEGORY_LO:
    case UTF8PROC_CATEGORY_ND:
    case UTF8PROC_CATEGORY_NL:
    case UTF8PROC_CATEGORY_NO:
      return CharClass::kWord;
    case UTF8PROC_CATEGORY_MN:
    case UTF8PROC_CATEGORY_MC:
    case UTF8PROC_CATEGORY_ME:
      return CharClass::kMark;
    default:
      return CharClass::kSeparator;
  }
}

// True when the apostrophe at `offset` starts a possessive "'s" that ends at a token boundary.
bool IsPossessiveSuffix(std::string_view text, size_t offset, size_t apostrophe_length) {
  const size_t s_offset = offset + apostrophe_length;
  if (s_offset >= text.size() || (text[s_offset] != 's' && text[s_offset] != 'S')) {
    return false;
  }
  const size_t after = s_offset + 1;
  return after == text.size() || Classify(DecodeAt(text, after).value) == CharClass::kSeparator;
}

void TruncateOnCodePointBoundary(std::string& term, size_t max_bytes) {
  if (term.size() <= max_bytes) {
    return;
  }
  size_t cut = max_bytes;
  // UTF-8 continuation bytes look like 10xxxxxx; back up until the cut is before a lead byte.
  while (cut > 0 && (static_cast<unsigned char>(term[cut]) & 0xC0) == 0x80) {
    --cut;
  }
  term.resize(cut);
}

}  // namespace

void Analyzer::StemmerDeleter::operator()(sb_stemmer* stemmer) const { sb_stemmer_delete(stemmer); }

Analyzer::Analyzer(StemmerPtr stemmer) : stemmer_(std::move(stemmer)) {}

absl::StatusOr<Analyzer> Analyzer::Create() {
  StemmerPtr stemmer(sb_stemmer_new("english", "UTF_8"));
  if (stemmer == nullptr) {
    return absl::InternalError("libstemmer could not create a UTF-8 English stemmer");
  }
  Analyzer analyzer(std::move(stemmer));
  // Stopwords are compared with analyzed terms, so they go through the same pipeline once.
  for (const std::string_view word : kStopwords) {
    for (Token& token : analyzer.Analyze(word)) {
      analyzer.stopwords_.insert(std::move(token.term));
    }
  }
  return analyzer;
}

std::vector<Token> Analyzer::Analyze(std::string_view text) {
  CHECK_LT(text.size(), size_t{std::numeric_limits<uint32_t>::max()});
  std::vector<Token> tokens;
  size_t token_begin = 0;
  bool in_token = false;
  // Where the most recent token ended, so a possessive can be recognised right after it.
  size_t last_token_end = std::string_view::npos;
  size_t offset = 0;
  while (offset < text.size()) {
    const CodePoint code_point = DecodeAt(text, offset);
    const CharClass char_class = Classify(code_point.value);
    if (char_class == CharClass::kWord || (char_class == CharClass::kMark && in_token)) {
      if (!in_token) {
        token_begin = offset;
        in_token = true;
      }
      offset += code_point.length;
      continue;
    }
    if (in_token) {
      AppendToken(text, token_begin, offset, tokens);
      last_token_end = offset;
      in_token = false;
    }
    const bool is_apostrophe =
        code_point.value == '\'' || code_point.value == kRightSingleQuotationMark;
    if (is_apostrophe && offset == last_token_end &&
        IsPossessiveSuffix(text, offset, code_point.length)) {
      offset += code_point.length + 1;
      continue;
    }
    offset += code_point.length;
  }
  if (in_token) {
    AppendToken(text, token_begin, text.size(), tokens);
  }
  return tokens;
}

void Analyzer::AppendToken(std::string_view text, size_t begin, size_t end,
                           std::vector<Token>& tokens) {
  const std::string_view folded = folder_.Fold(text.substr(begin, end - begin));
  if (folded.empty()) {
    return;
  }
  const sb_symbol* stemmed =
      sb_stemmer_stem(stemmer_.get(), reinterpret_cast<const sb_symbol*>(folded.data()),
                      static_cast<int>(folded.size()));
  // libstemmer returns null only when it cannot allocate, which this codebase treats as fatal.
  CHECK(stemmed != nullptr);
  std::string term(reinterpret_cast<const char*>(stemmed),
                   static_cast<size_t>(sb_stemmer_length(stemmer_.get())));
  TruncateOnCodePointBoundary(term, kMaxTermBytes);
  tokens.push_back(Token{.term = std::move(term),
                         .begin = static_cast<uint32_t>(begin),
                         .end = static_cast<uint32_t>(end),
                         .position = static_cast<uint32_t>(tokens.size())});
}

bool Analyzer::IsStopword(std::string_view term) const { return stopwords_.contains(term); }

}  // namespace osprey::text
