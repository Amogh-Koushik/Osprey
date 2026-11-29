#ifndef OSPREY_STORE_LOG_WRITER_H_
#define OSPREY_STORE_LOG_WRITER_H_

#include <memory>
#include <string_view>

#include "absl/status/status.h"
#include "osprey/store/env.h"

namespace osprey::store {

// Appends checksummed records to a write-ahead log file it owns. One thread at a time.
class LogWriter {
 public:
  explicit LogWriter(std::unique_ptr<WritableFile> file) : file_(std::move(file)) {}

  // InvalidArgument for payloads over kMaxLogPayloadBytes.
  [[nodiscard]] absl::Status AddRecord(std::string_view payload);
  [[nodiscard]] absl::Status Sync() { return file_->Sync(); }
  [[nodiscard]] absl::Status Close() { return file_->Close(); }

 private:
  std::unique_ptr<WritableFile> file_;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_LOG_WRITER_H_
