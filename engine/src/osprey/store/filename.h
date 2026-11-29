#ifndef OSPREY_STORE_FILENAME_H_
#define OSPREY_STORE_FILENAME_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "osprey/store/env.h"

namespace osprey::store {

enum class FileType : uint8_t { kLog, kTable, kManifest, kCurrent, kLock, kTemp };

struct ParsedFileName {
  FileType type = FileType::kLog;
  uint64_t number = 0;
  friend bool operator==(const ParsedFileName&, const ParsedFileName&) = default;
};

std::string LogFileName(std::string_view dir, uint64_t number);
std::string TableFileName(std::string_view dir, uint64_t number);
std::string ManifestFileName(std::string_view dir, uint64_t number);
std::string TempFileName(std::string_view dir, uint64_t number);
std::string CurrentFileName(std::string_view dir);
std::string LockFileName(std::string_view dir);

// Recognises the names above (without the directory); nullopt for anything else.
[[nodiscard]] std::optional<ParsedFileName> ParseFileName(std::string_view name);

// Points CURRENT at a manifest atomically: write a temporary file, sync it, rename it over
// CURRENT, then sync the directory so the rename itself survives a crash.
[[nodiscard]] absl::Status SetCurrentFile(Env& env, std::string_view dir, uint64_t manifest_number);

}  // namespace osprey::store

#endif  // OSPREY_STORE_FILENAME_H_
