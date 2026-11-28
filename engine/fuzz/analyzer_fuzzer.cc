#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "osprey/text/analyzer.h"
#include "utf8proc.h"

namespace {

// Checks the analyzer's contract on arbitrary bytes; any violated CHECK is reported as a crash.
void CheckTokens(std::string_view text, const std::vector<osprey::text::Token>& tokens) {
  uint32_t previous_end = 0;
  for (size_t i = 0; i < tokens.size(); ++i) {
    const osprey::text::Token& token = tokens[i];
    CHECK_LT(token.begin, token.end);
    CHECK_LE(token.end, text.size());
    CHECK_GE(token.begin, previous_end);
    CHECK_EQ(token.position, i);
    CHECK(!token.term.empty());
    CHECK_LE(token.term.size(), osprey::text::kMaxTermBytes);
    // A token's bytes decode completely, so neither end falls inside a valid multi-byte sequence.
    // A stray continuation byte next to a token is fine: it is invalid input, read as U+FFFD.
    const std::string_view piece = text.substr(token.begin, token.end - token.begin);
    for (size_t offset = 0; offset < piece.size();) {
      utf8proc_int32_t code_point = 0;
      const utf8proc_ssize_t length =
          utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(piece.data() + offset),
                           static_cast<utf8proc_ssize_t>(piece.size() - offset), &code_point);
      CHECK_GT(length, 0);
      offset += static_cast<size_t>(length);
    }
    previous_end = token.end;
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  static absl::StatusOr<osprey::text::Analyzer> analyzer = osprey::text::Analyzer::Create();
  CHECK(analyzer.ok()) << analyzer.status();
  const std::string_view text(reinterpret_cast<const char*>(data), size);
  const std::vector<osprey::text::Token> tokens = analyzer->Analyze(text);
  CheckTokens(text, tokens);
  // Analysis is deterministic: the same input gives the same tokens again.
  CHECK(analyzer->Analyze(text) == tokens);
  return 0;
}
