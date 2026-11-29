#include "osprey/store/filename.h"

#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "osprey/store/env.h"

namespace osprey::store {
namespace {

std::string Numbered(std::string_view dir, uint64_t number, std::string_view suffix) {
  return std::format("{}/{:06}{}", dir, number, suffix);
}

std::optional<uint64_t> ParseNumber(std::string_view digits) {
  uint64_t number = 0;
  if (digits.empty() || digits.find_first_not_of("0123456789") != std::string_view::npos ||
      !absl::SimpleAtoi(digits, &number)) {
    return std::nullopt;
  }
  return number;
}

}  // namespace

std::string LogFileName(std::string_view dir, uint64_t number) {
  return Numbered(dir, number, ".log");
}

std::string TableFileName(std::string_view dir, uint64_t number) {
  return Numbered(dir, number, ".sst");
}

std::string TempFileName(std::string_view dir, uint64_t number) {
  return Numbered(dir, number, ".dbtmp");
}

std::string ManifestFileName(std::string_view dir, uint64_t number) {
  return std::format("{}/MANIFEST-{:06}", dir, number);
}

std::string CurrentFileName(std::string_view dir) { return absl::StrCat(dir, "/CURRENT"); }

std::string LockFileName(std::string_view dir) { return absl::StrCat(dir, "/LOCK"); }

std::optional<ParsedFileName> ParseFileName(std::string_view name) {
  if (name == "CURRENT") {
    return ParsedFileName{.type = FileType::kCurrent, .number = 0};
  }
  if (name == "LOCK") {
    return ParsedFileName{.type = FileType::kLock, .number = 0};
  }
  if (name.starts_with("MANIFEST-")) {
    const std::optional<uint64_t> number = ParseNumber(name.substr(9));
    if (!number.has_value()) {
      return std::nullopt;
    }
    return ParsedFileName{.type = FileType::kManifest, .number = *number};
  }
  const size_t dot = name.find('.');
  if (dot == std::string_view::npos) {
    return std::nullopt;
  }
  const std::optional<uint64_t> number = ParseNumber(name.substr(0, dot));
  if (!number.has_value()) {
    return std::nullopt;
  }
  const std::string_view suffix = name.substr(dot);
  if (suffix == ".log") {
    return ParsedFileName{.type = FileType::kLog, .number = *number};
  }
  if (suffix == ".sst") {
    return ParsedFileName{.type = FileType::kTable, .number = *number};
  }
  if (suffix == ".dbtmp") {
    return ParsedFileName{.type = FileType::kTemp, .number = *number};
  }
  return std::nullopt;
}

absl::Status SetCurrentFile(Env& env, std::string_view dir, uint64_t manifest_number) {
  const std::string temp = TempFileName(dir, manifest_number);
  absl::StatusOr<std::unique_ptr<WritableFile>> file = env.NewWritableFile(temp);
  if (!file.ok()) {
    return file.status();
  }
  const std::string contents = std::format("MANIFEST-{:06}\n", manifest_number);
  absl::Status status = (*file)->Append(contents);
  if (status.ok()) {
    status = (*file)->Sync();
  }
  if (status.ok()) {
    status = (*file)->Close();
  }
  if (status.ok()) {
    status = env.RenameFile(temp, CurrentFileName(dir));
  }
  if (status.ok()) {
    status = env.SyncDir(std::string(dir));
  }
  return status;
}

}  // namespace osprey::store
