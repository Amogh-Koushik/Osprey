#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "osprey/store/log_reader.h"
#include "osprey/store/log_writer.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/version_edit.h"
#include "osprey/store/write_batch.h"

namespace {

constexpr char kPath[] = "/l/000001.log";

// Reads every record, and decodes each as both a write batch and a manifest edit, since those
// are the payloads logs and manifests hold. A decoded edit must encode back to an equal edit.
std::vector<std::string> ReadAll(osprey::store::MemEnv& env, bool* torn) {
  absl::StatusOr<std::unique_ptr<osprey::store::SequentialFile>> file =
      env.NewSequentialFile(kPath);
  CHECK_OK(file.status());
  osprey::store::LogReader reader(*std::move(file));
  std::vector<std::string> records;
  while (true) {
    absl::StatusOr<std::optional<std::string>> record = reader.ReadRecord();
    CHECK_OK(record.status());
    if (!record->has_value()) {
      break;
    }
    absl::StatusOr<osprey::store::WriteBatch> batch =
        osprey::store::WriteBatch::FromContents(**record);
    if (batch.ok()) {
      (void)batch->ForEach([](osprey::store::ValueType, std::string_view, std::string_view) {});
    }
    absl::StatusOr<osprey::store::VersionEdit> edit = osprey::store::VersionEdit::Decode(**record);
    if (edit.ok()) {
      std::string encoded;
      edit->EncodeTo(encoded);
      absl::StatusOr<osprey::store::VersionEdit> again =
          osprey::store::VersionEdit::Decode(encoded);
      CHECK_OK(again.status());
      CHECK(*again == *edit);
    }
    records.push_back(**std::move(record));
  }
  const uint64_t size = *env.GetFileSize(kPath);
  CHECK_LE(reader.ValidEndOffset(), size);
  CHECK(reader.TailWasTorn() || reader.ValidEndOffset() == size);
  CHECK(!reader.FoundDamage() || reader.TailWasTorn());
  *torn = reader.TailWasTorn();
  return records;
}

}  // namespace

// The first byte picks a mode. 0: the rest is a log file, which may be anything. 1: the rest is
// cut into records, written with LogWriter, and must read back exactly with no torn tail.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) {
    return 0;
  }
  std::string_view input(reinterpret_cast<const char*>(data) + 1, size - 1);
  osprey::store::MemEnv env;
  CHECK_OK(env.CreateDir("/l"));
  absl::StatusOr<std::unique_ptr<osprey::store::WritableFile>> file = env.NewWritableFile(kPath);
  CHECK_OK(file.status());
  std::vector<std::string> written;
  if (data[0] % 2 == 0) {
    CHECK_OK((*file)->Append(input));
  } else {
    osprey::store::LogWriter writer(*std::move(file));
    while (!input.empty()) {
      const size_t length = std::min<size_t>(static_cast<uint8_t>(input[0]), input.size() - 1);
      written.emplace_back(input.substr(1, length));
      CHECK_OK(writer.AddRecord(written.back()));
      input.remove_prefix(1 + length);
    }
  }
  bool torn = false;
  const std::vector<std::string> read = ReadAll(env, &torn);
  if (data[0] % 2 == 1) {
    CHECK(!torn);
    CHECK(read == written);
  }
  return 0;
}
