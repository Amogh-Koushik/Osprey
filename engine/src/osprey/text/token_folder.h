#ifndef OSPREY_TEXT_TOKEN_FOLDER_H_
#define OSPREY_TEXT_TOKEN_FOLDER_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace osprey::text {

// Folds the text of one token for indexing: Unicode NFKC, full case folding and removal of
// combining marks, so "Café", "CAFE" and "café" all become "cafe".
//
// Buffers are reused across calls, so folding allocates only while they grow. Not thread-safe;
// each Analyzer owns one.
class TokenFolder {
 public:
  // `token` must be valid UTF-8. The returned view stays valid until the next call.
  std::string_view Fold(std::string_view token);

 private:
  std::vector<int32_t> code_points_;
  std::string folded_;
};

}  // namespace osprey::text

#endif  // OSPREY_TEXT_TOKEN_FOLDER_H_
