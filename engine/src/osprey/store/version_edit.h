#ifndef OSPREY_STORE_VERSION_EDIT_H_
#define OSPREY_STORE_VERSION_EDIT_H_

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "osprey/store/dbformat.h"

namespace osprey::store {

inline constexpr int kNumLevels = 7;

// One table file in a version. Keys are internal keys.
struct FileMetaData {
  uint64_t number = 0;
  uint64_t size = 0;
  std::string smallest;
  std::string largest;

  friend bool operator==(const FileMetaData&, const FileMetaData&) = default;
};

// A change to the set of table files and counters, appended to the manifest (decision 0092).
struct VersionEdit {
  std::optional<uint64_t> log_number;
  std::optional<uint64_t> next_file_number;
  std::optional<SequenceNumber> last_sequence;
  // (level, internal key) where the next compaction of that level starts.
  std::vector<std::pair<int, std::string>> compact_pointers;
  // (level, file number)
  std::set<std::pair<int, uint64_t>> deleted_files;
  std::vector<std::pair<int, FileMetaData>> new_files;

  void EncodeTo(std::string& out) const;
  // DataLoss for unknown tags, truncated fields and levels outside [0, kNumLevels).
  [[nodiscard]] static absl::StatusOr<VersionEdit> Decode(std::string_view input);

  friend bool operator==(const VersionEdit&, const VersionEdit&) = default;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_VERSION_EDIT_H_
