#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "osprey/store/block_cache.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/env.h"
#include "osprey/store/iterator.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/options.h"
#include "osprey/store/table.h"
#include "osprey/store/table_builder.h"
#include "osprey/store/write_batch.h"

namespace {

using osprey::store::BlockCache;
using osprey::store::InternalIterator;
using osprey::store::MemEnv;
using osprey::store::ReadOptions;
using osprey::store::Table;

constexpr char kPath[] = "/t/000001.sst";

std::unique_ptr<Table> OpenTable(MemEnv& env, BlockCache& cache) {
  absl::StatusOr<std::unique_ptr<osprey::store::RandomAccessFile>> file =
      env.NewRandomAccessFile(kPath);
  CHECK_OK(file.status());
  absl::StatusOr<std::unique_ptr<Table>> table =
      Table::Open(*std::move(file), *env.GetFileSize(kPath), &cache, 1);
  return table.ok() ? *std::move(table) : nullptr;
}

void WriteFile(MemEnv& env, std::string_view bytes) {
  absl::StatusOr<std::unique_ptr<osprey::store::WritableFile>> file = env.NewWritableFile(kPath);
  CHECK_OK(file.status());
  CHECK_OK((*file)->Append(bytes));
}

// Reads every entry both ways and from a few seeks; returns the forward entries if the table
// reported no error. Bounded, so a loop inside the reader shows up as a failed CHECK.
std::map<std::string, std::string> Exercise(const Table& table, size_t limit, bool* clean) {
  std::map<std::string, std::string> entries;
  const std::unique_ptr<InternalIterator> it = table.NewIterator(ReadOptions{});
  size_t steps = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    CHECK_LE(++steps, limit);
    entries.emplace(std::string(it->Key()), std::string(it->Value()));
  }
  *clean = it->ReadStatus().ok();
  steps = 0;
  for (it->SeekToLast(); it->Valid(); it->Prev()) {
    CHECK_LE(++steps, limit);
  }
  for (const auto& [key, value] : entries) {
    it->Seek(key);
    (void)table.KeyMayMatch(osprey::store::ExtractUserKey(key));
  }
  return entries;
}

// Builds a table from key and value pairs cut out of the input, so reads can be checked exactly.
std::map<std::string, std::string> BuildFrom(MemEnv& env, std::string_view input) {
  std::map<std::string, std::string> pairs;
  uint64_t sequence = 1;
  while (input.size() >= 2) {
    const size_t key_size = std::min<size_t>(static_cast<uint8_t>(input[0]) % 32, input.size() - 2);
    const size_t value_size =
        std::min<size_t>(static_cast<uint8_t>(input[1]) % 200, input.size() - 2 - key_size);
    std::string key;
    osprey::store::AppendInternalKey(input.substr(2, key_size), sequence++,
                                     osprey::store::ValueType::kValue, key);
    pairs.emplace(std::move(key), std::string(input.substr(2 + key_size, value_size)));
    input.remove_prefix(2 + key_size + value_size);
  }
  // Internal-key order, which the builder requires.
  std::map<std::string, std::string, bool (*)(const std::string&, const std::string&)> ordered(
      [](const std::string& a, const std::string& b) {
        return osprey::store::InternalKeyComparator{}(a, b) < 0;
      });
  ordered.insert(pairs.begin(), pairs.end());
  absl::StatusOr<std::unique_ptr<osprey::store::WritableFile>> file = env.NewWritableFile(kPath);
  CHECK_OK(file.status());
  osprey::store::TableOptions options;
  options.block_bytes = 256;
  osprey::store::TableBuilder builder(options, file->get());
  for (const auto& [key, value] : ordered) {
    builder.Add(key, value);
  }
  CHECK_OK(builder.Finish());
  return pairs;
}

std::string ReadFile(MemEnv& env) {
  const uint64_t size = *env.GetFileSize(kPath);
  std::string bytes(size, '\0');
  absl::StatusOr<std::unique_ptr<osprey::store::RandomAccessFile>> file =
      env.NewRandomAccessFile(kPath);
  CHECK_OK(file.status());
  return std::string(*(*file)->Read(0, size, bytes.data()));
}

}  // namespace

// The first byte picks a mode. 0: the rest is a table file, which may be anything. 1: the rest
// builds a table that must read back exactly. 2: as 1, then the table's bytes are damaged by
// XOR with the input, and every entry read without an error must be one that was written.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) {
    return 0;
  }
  const std::string_view input(reinterpret_cast<const char*>(data) + 1, size - 1);
  MemEnv env;
  CHECK_OK(env.CreateDir("/t"));
  BlockCache cache(size_t{1} << 16, 4);
  const int mode = data[0] % 3;
  std::map<std::string, std::string> written;
  if (mode == 0) {
    WriteFile(env, input);
  } else {
    written = BuildFrom(env, input);
    if (mode == 2) {
      std::string bytes = ReadFile(env);
      for (size_t i = 0; i < input.size() && !bytes.empty(); ++i) {
        bytes[(i * 131) % bytes.size()] ^= input[i];
      }
      WriteFile(env, bytes);
    }
  }
  const std::unique_ptr<Table> table = OpenTable(env, cache);
  if (table == nullptr) {
    CHECK_NE(mode, 1) << "a freshly built table failed to open";
    return 0;
  }
  bool clean = false;
  const std::map<std::string, std::string> read = Exercise(*table, (size * 4) + 16, &clean);
  if (mode == 1) {
    CHECK(clean);
    CHECK(read == written);
  } else if (mode == 2 && clean) {
    // Every block has a checksum, so damage that is not reported must not change any entry.
    for (const auto& [key, value] : read) {
      auto it = written.find(key);
      CHECK(it != written.end() && it->second == value);
    }
  }
  return 0;
}
