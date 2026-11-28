#include "osprey/text/token_folder.h"

#include <algorithm>
#include <cstddef>
#include <string_view>

#include "absl/log/check.h"
#include "utf8proc.h"

namespace osprey::text {
namespace {

constexpr auto kFoldOptions = static_cast<utf8proc_option_t>(
    UTF8PROC_STABLE | UTF8PROC_COMPAT | UTF8PROC_COMPOSE | UTF8PROC_CASEFOLD | UTF8PROC_STRIPMARK);

bool IsAscii(std::string_view text) {
  return std::ranges::all_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x80; });
}

}  // namespace

std::string_view TokenFolder::Fold(std::string_view token) {
  // For ASCII, NFKC and mark stripping change nothing and case folding is plain lowercasing.
  if (IsAscii(token)) {
    folded_.assign(token);
    for (char& c : folded_) {
      if (c >= 'A' && c <= 'Z') {
        c = static_cast<char>(c - 'A' + 'a');
      }
    }
    return folded_;
  }
  const auto* bytes = reinterpret_cast<const utf8proc_uint8_t*>(token.data());
  const auto length = static_cast<utf8proc_ssize_t>(token.size());
  utf8proc_ssize_t count = 0;
  while (true) {
    count = utf8proc_decompose(bytes, length, code_points_.data(),
                               static_cast<utf8proc_ssize_t>(code_points_.size()), kFoldOptions);
    CHECK_GE(count, 0) << utf8proc_errmsg(count);
    if (static_cast<size_t>(count) <= code_points_.size()) {
      break;
    }
    // utf8proc reports the size it needs when the buffer is too small; grow and decompose again.
    code_points_.resize(static_cast<size_t>(count));
  }
  // Re-encoding composes the code points and writes UTF-8 over the same buffer, which is always
  // large enough because a code point never takes more than four bytes.
  const utf8proc_ssize_t encoded = utf8proc_reencode(code_points_.data(), count, kFoldOptions);
  CHECK_GE(encoded, 0) << utf8proc_errmsg(encoded);
  folded_.assign(reinterpret_cast<const char*>(code_points_.data()), static_cast<size_t>(encoded));
  return folded_;
}

}  // namespace osprey::text
