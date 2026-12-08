#ifndef OSPREY_BENCH_STORE_H_
#define OSPREY_BENCH_STORE_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace osprey::bench {

// A position in a store's keys, for scans and seeks.
class Cursor {
 public:
  Cursor() = default;
  Cursor(const Cursor&) = delete;
  Cursor& operator=(const Cursor&) = delete;
  Cursor(Cursor&&) = delete;
  Cursor& operator=(Cursor&&) = delete;
  virtual ~Cursor() = default;

  virtual void SeekToFirst() = 0;
  virtual void Seek(std::string_view target) = 0;
  virtual void Next() = 0;
  [[nodiscard]] virtual bool Valid() const = 0;
  // Bytes of the current key and value.
  [[nodiscard]] virtual size_t EntryBytes() const = 0;
};

// The operations db_bench times, over one engine, with byte counters taken from a wrapper around
// the engine's own file layer, so every engine is measured the same way.
class Store {
 public:
  Store() = default;
  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;
  Store(Store&&) = delete;
  Store& operator=(Store&&) = delete;
  virtual ~Store() = default;

  virtual void Put(std::string_view key, std::string_view value, bool sync) = 0;
  // Bytes of key and value found, or zero if the key is absent.
  virtual size_t Get(std::string_view key) = 0;
  [[nodiscard]] virtual std::unique_ptr<Cursor> NewCursor(bool fill_cache) = 0;
  // Returns once background flushes and compactions have finished.
  virtual void Settle() = 0;
  [[nodiscard]] virtual uint64_t BytesWritten() const = 0;
  [[nodiscard]] virtual uint64_t BytesRead() const = 0;
  // Files per level, for the report.
  [[nodiscard]] virtual std::string Levels() = 0;
  // Time writers were slowed or stopped, or -1 if the engine does not report it.
  [[nodiscard]] virtual int64_t StallMicros() = 0;
};

// `compress` false turns block compression off, to separate codec cost from engine cost.
using StoreFactory = std::function<std::unique_ptr<Store>(const std::string& dir,
                                                          size_t cache_bytes, bool compress)>;

// Every engine linked into this binary, by name.
[[nodiscard]] std::map<std::string, StoreFactory> Engines();

[[nodiscard]] std::unique_ptr<Store> OpenOsprey(const std::string& dir, size_t cache_bytes,
                                                bool compress);
[[nodiscard]] std::unique_ptr<Store> OpenLevelDb(const std::string& dir, size_t cache_bytes,
                                                 bool compress);

}  // namespace osprey::bench

#endif  // OSPREY_BENCH_STORE_H_
