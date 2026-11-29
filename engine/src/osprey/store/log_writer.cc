#include "osprey/store/log_writer.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/crc/crc32c.h"
#include "absl/status/status.h"
#include "osprey/base/coding.h"
#include "osprey/store/log_format.h"

namespace osprey::store {

absl::Status LogWriter::AddRecord(std::string_view payload) {
  if (payload.size() > kMaxLogPayloadBytes) {
    return absl::InvalidArgumentError("log record payload exceeds 64 MiB");
  }
  std::string checked;
  AppendFixed32(static_cast<uint32_t>(payload.size()), checked);
  checked.push_back(static_cast<char>(kLogFullRecord));
  const absl::crc32c_t crc = absl::ExtendCrc32c(absl::ComputeCrc32c(checked), payload);
  std::string header;
  AppendFixed32(static_cast<uint32_t>(crc), header);
  header += checked;
  if (absl::Status status = file_->Append(header); !status.ok()) {
    return status;
  }
  return file_->Append(payload);
}

}  // namespace osprey::store
