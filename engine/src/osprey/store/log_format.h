#ifndef OSPREY_STORE_LOG_FORMAT_H_
#define OSPREY_STORE_LOG_FORMAT_H_

#include <cstddef>
#include <cstdint>

namespace osprey::store {

// A write-ahead log record: crc32c (4) | length (4) | type (1) | payload. The checksum covers the
// length, the type and the payload, so a damaged length is detected rather than trusted.
inline constexpr size_t kLogHeaderBytes = 9;
inline constexpr uint8_t kLogFullRecord = 1;
// A longer length can only come from damage; refusing it avoids a huge allocation.
inline constexpr uint32_t kMaxLogPayloadBytes = 64U << 20;

}  // namespace osprey::store

#endif  // OSPREY_STORE_LOG_FORMAT_H_
