#include "osprey/store/log_reader.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/crc/crc32c.h"
#include "absl/status/statusor.h"
#include "osprey/base/coding.h"
#include "osprey/store/log_format.h"

namespace osprey::store {

absl::StatusOr<size_t> LogReader::ReadExactly(size_t n, char* out) {
  size_t total = 0;
  while (total < n) {
    absl::StatusOr<std::string_view> chunk = file_->Read(n - total, out + total);
    if (!chunk.ok()) {
      return chunk.status();
    }
    if (chunk->empty()) {
      break;
    }
    // Some implementations return a view of their own buffer; copy it into place.
    if (chunk->data() != out + total) {
      chunk->copy(out + total, chunk->size());
    }
    total += chunk->size();
  }
  return total;
}

absl::StatusOr<bool> LogReader::RestIsZero(std::string_view seen) {
  const auto is_zero = [](std::string_view bytes) {
    return bytes.find_first_not_of('\0') == std::string_view::npos;
  };
  if (!is_zero(seen)) {
    return false;
  }
  std::array<char, 4096> buffer{};
  while (true) {
    absl::StatusOr<size_t> got = ReadExactly(buffer.size(), buffer.data());
    if (!got.ok()) {
      return got.status();
    }
    if (!is_zero(std::string_view(buffer.data(), *got))) {
      return false;
    }
    if (*got < buffer.size()) {
      return true;
    }
  }
}

absl::StatusOr<std::optional<std::string>> LogReader::ReadRecord() {
  if (finished_) {
    return std::nullopt;
  }
  std::array<char, kLogHeaderBytes> header{};
  absl::StatusOr<size_t> got = ReadExactly(header.size(), header.data());
  if (!got.ok()) {
    return got.status();
  }
  finished_ = true;
  if (*got == 0) {
    return std::nullopt;
  }
  torn_ = true;
  if (*got < header.size()) {
    return std::nullopt;
  }
  const uint32_t length = DecodeFixed32(header.data() + 4);
  const auto type = static_cast<uint8_t>(header[8]);
  if (length > kMaxLogPayloadBytes || type != kLogFullRecord) {
    absl::StatusOr<bool> zero = RestIsZero(std::string_view(header.data(), header.size()));
    if (!zero.ok()) {
      return zero.status();
    }
    damaged_ = !*zero;
    return std::nullopt;
  }
  std::string payload(length, '\0');
  absl::StatusOr<size_t> body = ReadExactly(length, payload.data());
  if (!body.ok()) {
    return body.status();
  }
  if (*body < length) {
    return std::nullopt;
  }
  const absl::crc32c_t crc = absl::ExtendCrc32c(
      absl::ComputeCrc32c(std::string_view(header.data() + 4, kLogHeaderBytes - 4)), payload);
  if (static_cast<uint32_t>(crc) != DecodeFixed32(header.data())) {
    damaged_ = true;
    return std::nullopt;
  }
  torn_ = false;
  finished_ = false;
  valid_end_ += kLogHeaderBytes + length;
  return payload;
}

}  // namespace osprey::store
