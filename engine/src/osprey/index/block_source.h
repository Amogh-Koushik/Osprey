#ifndef OSPREY_INDEX_BLOCK_SOURCE_H_
#define OSPREY_INDEX_BLOCK_SOURCE_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "osprey/store/env.h"

namespace osprey::index {

// Read access to one immutable segment file. Segment readers fetch postings lists and stored
// blocks through it, so the I/O path (memory mapping or positioned reads) is a choice made when a
// segment is opened. Implementations are thread-safe for concurrent reads.
class BlockSource {
 public:
  BlockSource() = default;
  BlockSource(const BlockSource&) = delete;
  BlockSource& operator=(const BlockSource&) = delete;
  BlockSource(BlockSource&&) = delete;
  BlockSource& operator=(BlockSource&&) = delete;
  virtual ~BlockSource() = default;

  // Returns the `n` bytes at `offset`, as a view either into memory the source owns (valid while
  // the source lives) or into `scratch` (valid until `scratch` changes). A range past the end of
  // the file is DataLoss: segment offsets come from the segment's own files.
  [[nodiscard]] virtual absl::StatusOr<std::string_view> Read(uint64_t offset, size_t n,
                                                              std::string& scratch) const = 0;
  [[nodiscard]] virtual uint64_t Size() const = 0;
};

// Maps the whole file read-only; reads are views into the mapping, and the kernel's page cache
// decides what stays in memory.
class MmapSource final : public BlockSource {
 public:
  static absl::StatusOr<std::unique_ptr<MmapSource>> Open(const std::string& path);
  MmapSource(const MmapSource&) = delete;
  MmapSource& operator=(const MmapSource&) = delete;
  MmapSource(MmapSource&&) = delete;
  MmapSource& operator=(MmapSource&&) = delete;
  ~MmapSource() override;

  [[nodiscard]] absl::StatusOr<std::string_view> Read(uint64_t offset, size_t n,
                                                      std::string& scratch) const override;
  [[nodiscard]] uint64_t Size() const override { return size_; }

 private:
  MmapSource(void* mapping, uint64_t size) : mapping_(mapping), size_(size) {}

  // Not const: munmap takes the address as mapped. Reads only ever view it as const bytes.
  void* mapping_;
  uint64_t size_;
};

// Copies each read into the caller's buffer with a positioned read through an Env file, so a
// segment can live in any Env, including the in-memory one tests use.
class PreadSource final : public BlockSource {
 public:
  static absl::StatusOr<std::unique_ptr<PreadSource>> Open(store::Env& env,
                                                           const std::string& path);

  [[nodiscard]] absl::StatusOr<std::string_view> Read(uint64_t offset, size_t n,
                                                      std::string& scratch) const override;
  [[nodiscard]] uint64_t Size() const override { return size_; }

 private:
  PreadSource(std::unique_ptr<store::RandomAccessFile> file, uint64_t size)
      : file_(std::move(file)), size_(size) {}

  std::unique_ptr<store::RandomAccessFile> file_;
  uint64_t size_;
};

}  // namespace osprey::index

#endif  // OSPREY_INDEX_BLOCK_SOURCE_H_
