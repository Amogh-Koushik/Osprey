#ifndef OSPREY_INDEX_SEGMENT_FORMAT_H_
#define OSPREY_INDEX_SEGMENT_FORMAT_H_

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace osprey::index {

// Retrieval scores the combined text field (title, section path and body); the title field
// serves title: queries and title-match features. A dictionary key is the field's byte followed
// by the term, so each field's terms are one contiguous range.
enum class Field : uint8_t { kText = 0, kTitle = 1 };
inline constexpr int kFieldCount = 2;
inline constexpr std::array<std::string_view, kFieldCount> kFieldNames = {"text", "title"};

inline std::string FieldKey(Field field, std::string_view term) {
  std::string key(1, static_cast<char>(field));
  key.append(term);
  return key;
}

inline constexpr uint32_t kSegmentFormatVersion = 1;

inline constexpr std::string_view kMetaFile = "meta.pb";
inline constexpr std::string_view kTermsIndexFile = "terms.idx";
inline constexpr std::string_view kTermsDictFile = "terms.dict";
inline constexpr std::string_view kPostingsFile = "postings.doc";
inline constexpr std::string_view kPositionsFile = "postings.pos";
inline constexpr std::string_view kNormsFile = "norms";
inline constexpr std::string_view kStoredFile = "stored";
inline constexpr std::string_view kDocmapFile = "docmap";

}  // namespace osprey::index

#endif  // OSPREY_INDEX_SEGMENT_FORMAT_H_
