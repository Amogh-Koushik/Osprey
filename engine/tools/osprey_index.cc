// Index maintenance commands. Usage:
//   osprey_index export-ciff <segment directory> <output file>
// writes the segment's text field as CIFF for loading into other engines.

#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "osprey/index/ciff.h"
#include "osprey/index/segment.h"
#include "osprey/store/env.h"
#include "osprey/store/posix_env.h"

namespace {

absl::Status ExportCiffCommand(const std::string& segment_dir, const std::string& output) {
  osprey::store::PosixEnv env;
  absl::StatusOr<std::unique_ptr<osprey::index::Segment>> segment = osprey::index::Segment::Open(
      env, segment_dir, {.io = osprey::index::IoMode::kMmap, .verify_checksums = true});
  if (!segment.ok()) {
    return segment.status();
  }
  absl::StatusOr<std::unique_ptr<osprey::store::WritableFile>> out = env.NewWritableFile(output);
  if (!out.ok()) {
    return out.status();
  }
  const std::string description =
      absl::StrCat("Osprey segment ", (*segment)->Meta().segment_id(), ", text field");
  if (absl::Status status = osprey::index::ExportCiff(**segment, description, **out);
      !status.ok()) {
    return status;
  }
  if (absl::Status status = (*out)->Sync(); !status.ok()) {
    return status;
  }
  return (*out)->Close();
}

}  // namespace

int main(int argc, char** argv) {
  const std::span<char*> args(argv, static_cast<size_t>(argc));
  if (args.size() != 4 || std::string_view(args[1]) != "export-ciff") {
    std::fputs("usage: osprey_index export-ciff <segment directory> <output file>\n", stderr);
    return 2;
  }
  const absl::Status status = ExportCiffCommand(args[2], args[3]);
  if (!status.ok()) {
    std::fputs(absl::StrCat("osprey_index: ", status.ToString(), "\n").c_str(), stderr);
    return 1;
  }
  return 0;
}
