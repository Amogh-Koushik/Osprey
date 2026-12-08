#ifndef OSPREY_TESTS_STORE_TEST_UTIL_H_
#define OSPREY_TESTS_STORE_TEST_UTIL_H_

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>

#include "gtest/gtest.h"
#include "osprey/store/db.h"
#include "osprey/store/env.h"
#include "osprey/store/iterator.h"
#include "osprey/store/options.h"
#include "osprey/store/snapshot.h"

namespace osprey::store {

// Sizes small enough that a few thousand writes go through many flushes and compactions.
inline DbOptions SmallDbOptions(Env* env) {
  DbOptions options;
  options.env = env;
  options.create_if_missing = true;
  options.write_buffer_bytes = size_t{8} << 10;
  options.level1_max_bytes = uint64_t{64} << 10;
  options.max_file_bytes = uint64_t{16} << 10;
  return options;
}

// Lowercase letters, so values compress about as much as text does.
inline std::string RandomValue(std::mt19937_64& random, size_t size) {
  std::string value(size, '\0');
  for (char& c : value) {
    c = static_cast<char>('a' + (random() % 26));
  }
  return value;
}

// A number from the environment, so long runs can scale a test up without changing it.
inline std::optional<uint64_t> EnvNumber(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread starts; nothing calls setenv.
  const char* text = std::getenv(name);
  if (text == nullptr) {
    return std::nullopt;
  }
  const std::string_view view(text);
  uint64_t value = 0;
  const auto [end, error] = std::from_chars(view.data(), view.data() + view.size(), value);
  EXPECT_TRUE(error == std::errc() && end == view.data() + view.size()) << name << "=" << text;
  return value;
}

inline uint64_t EnvOr(const char* name, uint64_t fallback) {
  return EnvNumber(name).value_or(fallback);
}

inline std::map<std::string, std::string> ScanAll(Db& db, const Snapshot* snapshot = nullptr) {
  std::map<std::string, std::string> seen;
  const std::unique_ptr<InternalIterator> it = db.NewIterator(ReadOptions{.snapshot = snapshot});
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    seen[std::string(it->Key())] = std::string(it->Value());
  }
  EXPECT_TRUE(it->ReadStatus().ok()) << it->ReadStatus();
  return seen;
}

}  // namespace osprey::store

#endif  // OSPREY_TESTS_STORE_TEST_UTIL_H_
