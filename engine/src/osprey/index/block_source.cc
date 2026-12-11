#include "osprey/index/block_source.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "osprey/store/env.h"

namespace osprey::index {
namespace {

absl::Status CheckRange(uint64_t offset, size_t n, uint64_t size) {
  if (offset > size || n > size - offset) {
    return absl::DataLossError(absl::StrCat("read of ", n, " bytes at ", offset,
                                            " past the end of a ", size, "-byte file"));
  }
  return absl::OkStatus();
}

// Closes a descriptor on every return path of MmapSource::Open; the mapping outlives it.
class FileDescriptor {
 public:
  explicit FileDescriptor(int fd) : fd_(fd) {}
  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;
  FileDescriptor(FileDescriptor&&) = delete;
  FileDescriptor& operator=(FileDescriptor&&) = delete;
  ~FileDescriptor() {
    if (fd_ >= 0) {
      close(fd_);
    }
  }
  [[nodiscard]] int Get() const { return fd_; }

 private:
  int fd_;
};

}  // namespace

absl::StatusOr<std::unique_ptr<MmapSource>> MmapSource::Open(const std::string& path) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open(2) is variadic in POSIX itself.
  const FileDescriptor fd(open(path.c_str(), O_RDONLY | O_CLOEXEC));
  if (fd.Get() < 0) {
    return absl::ErrnoToStatus(errno, absl::StrCat("open ", path));
  }
  struct stat info{};
  if (fstat(fd.Get(), &info) != 0) {
    return absl::ErrnoToStatus(errno, absl::StrCat("fstat ", path));
  }
  const auto size = static_cast<uint64_t>(info.st_size);
  if (size == 0) {
    // mmap rejects a zero length; an empty file needs no mapping.
    return std::unique_ptr<MmapSource>(new MmapSource(nullptr, 0));
  }
  void* mapping = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd.Get(), 0);
  if (mapping == MAP_FAILED) {
    return absl::ErrnoToStatus(errno, absl::StrCat("mmap ", path));
  }
  return std::unique_ptr<MmapSource>(new MmapSource(mapping, size));
}

MmapSource::~MmapSource() {
  if (mapping_ != nullptr) {
    munmap(mapping_, size_);
  }
}

absl::StatusOr<std::string_view> MmapSource::Read(uint64_t offset, size_t n,
                                                  std::string& /*scratch*/) const {
  if (absl::Status status = CheckRange(offset, n, size_); !status.ok()) {
    return status;
  }
  return n == 0 ? std::string_view()
                : std::string_view(static_cast<const char*>(mapping_) + offset, n);
}

absl::StatusOr<std::unique_ptr<PreadSource>> PreadSource::Open(store::Env& env,
                                                               const std::string& path) {
  absl::StatusOr<uint64_t> size = env.GetFileSize(path);
  if (!size.ok()) {
    return size.status();
  }
  absl::StatusOr<std::unique_ptr<store::RandomAccessFile>> file = env.NewRandomAccessFile(path);
  if (!file.ok()) {
    return file.status();
  }
  return std::unique_ptr<PreadSource>(new PreadSource(*std::move(file), *size));
}

absl::StatusOr<std::string_view> PreadSource::Read(uint64_t offset, size_t n,
                                                   std::string& scratch) const {
  if (absl::Status status = CheckRange(offset, n, size_); !status.ok()) {
    return status;
  }
  scratch.resize(n);
  absl::StatusOr<std::string_view> read = file_->Read(offset, n, scratch.data());
  if (read.ok() && read->size() != n) {
    return absl::DataLossError(absl::StrCat("short read of ", read->size(), " of ", n, " bytes"));
  }
  return read;
}

}  // namespace osprey::index
