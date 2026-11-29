#ifndef OSPREY_STORE_LOG_READER_H_
#define OSPREY_STORE_LOG_READER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "absl/status/statusor.h"
#include "osprey/store/env.h"

namespace osprey::store {

// Reads write-ahead log records in order. Reading stops at the first record that is incomplete
// or fails its checksum, the torn tail a crash leaves; ValidEndOffset() then says where the
// log should be truncated. One thread at a time.
class LogReader {
 public:
  explicit LogReader(std::unique_ptr<SequentialFile> file) : file_(std::move(file)) {}

  // The next payload, or nullopt at the end of the valid records. Errors are I/O failures only.
  [[nodiscard]] absl::StatusOr<std::optional<std::string>> ReadRecord();

  // Bytes from the start of the file to the end of the last valid record read.
  [[nodiscard]] uint64_t ValidEndOffset() const { return valid_end_; }
  // Whether reading stopped at damaged or incomplete bytes rather than a clean end of file.
  [[nodiscard]] bool TailWasTorn() const { return torn_; }

 private:
  absl::StatusOr<size_t> ReadExactly(size_t n, char* out);

  std::unique_ptr<SequentialFile> file_;
  uint64_t valid_end_ = 0;
  bool torn_ = false;
  bool finished_ = false;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_LOG_READER_H_
