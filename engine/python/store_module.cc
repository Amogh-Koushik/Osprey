#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "osprey/store/db.h"
#include "osprey/store/iterator.h"
#include "osprey/store/options.h"
#include "osprey/store/posix_env.h"
#include "osprey/store/version_edit.h"
#include "osprey/store/write_batch.h"

namespace py = pybind11;

namespace osprey::store {
namespace {

// Every call returns its status as (code, message, ...) and never throws; the typed Python layer
// in osprey.store turns non-OK codes into exceptions. Store calls run with the GIL released.
using Status = std::tuple<int, std::string>;

Status ToTuple(const absl::Status& status) {
  return {static_cast<int>(status.code()), std::string(status.message())};
}

PosixEnv& SharedEnv() {
  static PosixEnv* env = new PosixEnv();
  return *env;
}

class NativeDb {
 public:
  static std::tuple<int, std::string, std::optional<NativeDb>> Open(const std::string& path,
                                                                    bool create_if_missing,
                                                                    size_t write_buffer_bytes,
                                                                    size_t block_cache_bytes) {
    DbOptions options;
    options.env = &SharedEnv();
    options.create_if_missing = create_if_missing;
    options.write_buffer_bytes = write_buffer_bytes;
    options.block_cache_bytes = block_cache_bytes;
    absl::StatusOr<std::unique_ptr<Db>> db;
    {
      const py::gil_scoped_release release;
      db = Db::Open(options, path);
    }
    if (!db.ok()) {
      return {static_cast<int>(db.status().code()), std::string(db.status().message()),
              std::nullopt};
    }
    return {0, "", NativeDb(*std::move(db))};
  }

  std::tuple<int, std::string, py::bytes> Get(const std::string& key) {
    if (db_ == nullptr) {
      return {static_cast<int>(absl::StatusCode::kFailedPrecondition), "database is closed",
              py::bytes()};
    }
    absl::StatusOr<std::string> value;
    {
      const py::gil_scoped_release release;
      value = db_->Get(ReadOptions{}, key);
    }
    if (!value.ok()) {
      return {static_cast<int>(value.status().code()), std::string(value.status().message()),
              py::bytes()};
    }
    return {0, "", py::bytes(*value)};
  }

  // One status for the whole call; a missing key is None, any other error stops the call.
  std::tuple<int, std::string, std::vector<std::optional<py::bytes>>> MultiGet(
      const std::vector<std::string>& keys) {
    std::vector<std::optional<py::bytes>> out;
    if (db_ == nullptr) {
      return {static_cast<int>(absl::StatusCode::kFailedPrecondition), "database is closed", out};
    }
    std::vector<absl::StatusOr<std::string>> values;
    values.reserve(keys.size());
    {
      const py::gil_scoped_release release;
      for (const std::string& key : keys) {
        values.push_back(db_->Get(ReadOptions{}, key));
      }
    }
    out.reserve(keys.size());
    for (absl::StatusOr<std::string>& value : values) {
      if (value.ok()) {
        out.emplace_back(py::bytes(*value));
      } else if (absl::IsNotFound(value.status())) {
        out.emplace_back(std::nullopt);
      } else {
        return {static_cast<int>(value.status().code()), std::string(value.status().message()), {}};
      }
    }
    return {0, "", std::move(out)};
  }

  // Each record is (is_put, key, value); deletes ignore the value.
  Status Write(const std::vector<std::tuple<bool, std::string, std::string>>& records, bool sync) {
    if (db_ == nullptr) {
      return {static_cast<int>(absl::StatusCode::kFailedPrecondition), "database is closed"};
    }
    WriteBatch batch;
    for (const auto& [is_put, key, value] : records) {
      if (is_put) {
        batch.Put(key, value);
      } else {
        batch.Delete(key);
      }
    }
    const py::gil_scoped_release release;
    return ToTuple(db_->Write(WriteOptions{.sync = sync}, &batch));
  }

  // Entries whose keys start with `prefix`, in key order; `limit` of zero means no limit.
  std::tuple<int, std::string, std::vector<std::pair<py::bytes, py::bytes>>> Scan(
      const std::string& prefix, size_t limit) {
    std::vector<std::pair<py::bytes, py::bytes>> out;
    if (db_ == nullptr) {
      return {static_cast<int>(absl::StatusCode::kFailedPrecondition), "database is closed", out};
    }
    std::vector<std::pair<std::string, std::string>> entries;
    absl::Status status;
    {
      const py::gil_scoped_release release;
      // A scan reads each block once, so it does not fill the cache.
      const std::unique_ptr<InternalIterator> it =
          db_->NewIterator(ReadOptions{.fill_cache = false});
      for (it->Seek(prefix); it->Valid() && it->Key().starts_with(prefix); it->Next()) {
        if (limit != 0 && entries.size() >= limit) {
          break;
        }
        entries.emplace_back(std::string(it->Key()), std::string(it->Value()));
      }
      status = it->ReadStatus();
    }
    if (!status.ok()) {
      return {static_cast<int>(status.code()), std::string(status.message()), out};
    }
    out.reserve(entries.size());
    for (auto& [key, value] : entries) {
      out.emplace_back(py::bytes(key), py::bytes(value));
    }
    return {0, "", std::move(out)};
  }

  Status Checkpoint(const std::string& path) {
    if (db_ == nullptr) {
      return {static_cast<int>(absl::StatusCode::kFailedPrecondition), "database is closed"};
    }
    const py::gil_scoped_release release;
    return ToTuple(db_->Checkpoint(path));
  }

  // Files and bytes per level, stall time and cache use, for Health and the CLI.
  py::dict Stats() {
    py::dict stats;
    if (db_ == nullptr) {
      return stats;
    }
    std::vector<int> files;
    std::vector<uint64_t> bytes;
    for (int level = 0; level < kNumLevels; ++level) {
      files.push_back(db_->NumFilesAtLevel(level));
      bytes.push_back(db_->BytesAtLevel(level));
    }
    stats["files_per_level"] = files;
    stats["bytes_per_level"] = bytes;
    stats["stall_micros"] = db_->StallMicros();
    stats["block_cache_bytes"] = db_->BlockCacheBytes();
    return stats;
  }

  void Close() {
    const py::gil_scoped_release release;
    db_.reset();
  }

 private:
  explicit NativeDb(std::unique_ptr<Db> db) : db_(std::move(db)) {}

  std::shared_ptr<Db> db_;
};

}  // namespace
}  // namespace osprey::store

PYBIND11_MODULE(_store, module) {
  using osprey::store::NativeDb;
  module.doc() = "Native bindings for the Osprey store; use osprey.store instead.";
  py::class_<NativeDb>(module, "NativeDb")
      .def_static("open", &NativeDb::Open)
      .def("get", &NativeDb::Get)
      .def("multi_get", &NativeDb::MultiGet)
      .def("write", &NativeDb::Write)
      .def("scan", &NativeDb::Scan)
      .def("checkpoint", &NativeDb::Checkpoint)
      .def("stats", &NativeDb::Stats)
      .def("close", &NativeDb::Close);
}
