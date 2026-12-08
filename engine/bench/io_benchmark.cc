// Random reads from one large file through mmap, pread and io_uring: block sizes, threads, and a
// cold or warm page cache. The numbers choose the default BlockSource for index segments.

#include <fcntl.h>
#include <liburing.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/log/check.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"

ABSL_FLAG(std::string, file, "", "Test file; created with random bytes if missing.");
ABSL_FLAG(int64_t, file_mb, 4096, "Size of the test file in MiB.");
ABSL_FLAG(int64_t, reads_per_thread, 20000, "Random reads per thread per configuration.");
ABSL_FLAG(std::string, modes, "pread,mmap,mmap_random,mmap_populated,uring",
          "Read paths to measure.");
ABSL_FLAG(std::string, blocks, "4096,65536", "Read sizes in bytes.");
ABSL_FLAG(std::string, threads, "1,8", "Thread counts.");
ABSL_FLAG(int64_t, queue_depth, 16, "Reads in flight per thread for io_uring.");

namespace {

using Clock = std::chrono::steady_clock;

struct Config {
  std::string mode;
  size_t block;
  int threads;
  bool cold;
};

struct ThreadResult {
  std::vector<double> latencies_us;
  uint64_t checksum = 0;
};

class Fd {
 public:
  explicit Fd(int fd) : fd_(fd) { CHECK_GE(fd_, 0) << std::strerror(errno); }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  ~Fd() { close(fd_); }
  [[nodiscard]] int get() const { return fd_; }

 private:
  int fd_;
};

void EnsureFile(const std::string& path, uint64_t size) {
  struct stat info{};
  if (stat(path.c_str(), &info) == 0 && static_cast<uint64_t>(info.st_size) == size) {
    return;
  }
  const Fd fd(open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644));
  std::mt19937_64 random(1);
  std::vector<uint64_t> chunk((4 << 20) / sizeof(uint64_t));
  for (uint64_t written = 0; written < size; written += chunk.size() * sizeof(uint64_t)) {
    for (uint64_t& word : chunk) {
      word = random();
    }
    CHECK_EQ(write(fd.get(), chunk.data(), chunk.size() * sizeof(uint64_t)),
             static_cast<ssize_t>(chunk.size() * sizeof(uint64_t)));
  }
  CHECK_EQ(fsync(fd.get()), 0);
}

// Drops the file's pages from the page cache, so the next reads go to the disk. The file is
// clean (synced), so the kernel can discard every page.
void Evict(const std::string& path) {
  const Fd fd(open(path.c_str(), O_RDONLY | O_CLOEXEC));
  CHECK_EQ(posix_fadvise(fd.get(), 0, 0, POSIX_FADV_DONTNEED), 0);
}

void Warm(const std::string& path) {
  const Fd fd(open(path.c_str(), O_RDONLY | O_CLOEXEC));
  std::vector<char> buffer(4 << 20);
  while (read(fd.get(), buffer.data(), buffer.size()) > 0) {
  }
}

std::vector<uint64_t> Offsets(uint64_t seed, size_t count, uint64_t file_size, size_t block) {
  std::mt19937_64 random(seed);
  std::vector<uint64_t> offsets(count);
  const uint64_t slots = file_size / block;
  for (uint64_t& offset : offsets) {
    offset = (random() % slots) * block;
  }
  return offsets;
}

uint64_t Fold(const char* data, size_t n) {
  uint64_t first = 0;
  uint64_t last = 0;
  std::memcpy(&first, data, sizeof(first));
  std::memcpy(&last, data + n - sizeof(last), sizeof(last));
  return first ^ last;
}

ThreadResult ReadWithPread(int fd, const std::vector<uint64_t>& offsets, size_t block) {
  ThreadResult result;
  std::vector<char> buffer(block);
  for (const uint64_t offset : offsets) {
    const auto start = Clock::now();
    CHECK_EQ(pread(fd, buffer.data(), block, static_cast<off_t>(offset)),
             static_cast<ssize_t>(block));
    result.checksum += Fold(buffer.data(), block);
    result.latencies_us.push_back(
        std::chrono::duration<double, std::micro>(Clock::now() - start).count());
  }
  return result;
}

// Copies each block out of the mapping, the way a decoder would consume every byte of it.
ThreadResult ReadWithMmap(const char* map, const std::vector<uint64_t>& offsets, size_t block) {
  ThreadResult result;
  std::vector<char> buffer(block);
  for (const uint64_t offset : offsets) {
    const auto start = Clock::now();
    std::memcpy(buffer.data(), map + offset, block);
    result.checksum += Fold(buffer.data(), block);
    result.latencies_us.push_back(
        std::chrono::duration<double, std::micro>(Clock::now() - start).count());
  }
  return result;
}

// Keeps queue_depth reads in flight; each latency is from submitting a batch to reaping it.
ThreadResult ReadWithUring(int fd, const std::vector<uint64_t>& offsets, size_t block,
                           unsigned queue_depth) {
  ThreadResult result;
  io_uring ring{};
  CHECK_EQ(io_uring_queue_init(queue_depth, &ring, 0), 0);
  std::vector<std::vector<char>> buffers(queue_depth, std::vector<char>(block));
  for (size_t begin = 0; begin < offsets.size(); begin += queue_depth) {
    const size_t batch = std::min<size_t>(queue_depth, offsets.size() - begin);
    const auto start = Clock::now();
    for (size_t i = 0; i < batch; ++i) {
      io_uring_sqe* sqe = io_uring_get_sqe(&ring);
      io_uring_prep_read(sqe, fd, buffers[i].data(), static_cast<unsigned>(block),
                         offsets[begin + i]);
    }
    CHECK_EQ(io_uring_submit(&ring), static_cast<int>(batch));
    for (size_t i = 0; i < batch; ++i) {
      io_uring_cqe* cqe = nullptr;
      CHECK_EQ(io_uring_wait_cqe(&ring, &cqe), 0);
      CHECK_EQ(cqe->res, static_cast<int>(block));
      io_uring_cqe_seen(&ring, cqe);
    }
    const double elapsed = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
    for (size_t i = 0; i < batch; ++i) {
      result.checksum += Fold(buffers[i].data(), block);
      result.latencies_us.push_back(elapsed);
    }
  }
  io_uring_queue_exit(&ring);
  return result;
}

double Percentile(std::vector<double>& values, double p) {
  const size_t index = std::min(values.size() - 1, static_cast<size_t>(p * values.size()));
  std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(index),
                   values.end());
  return values[index];
}

void Run(const Config& config, const std::string& path, uint64_t file_size) {
  if (config.cold) {
    Evict(path);
  } else {
    Warm(path);
  }
  const Fd fd(open(path.c_str(), O_RDONLY | O_CLOEXEC));
  char* map = nullptr;
  if (config.mode.starts_with("mmap")) {
    // mmap_populated maps every page up front, the steady state of a long-running server whose
    // mapping has been touched before; the other modes start each run with an empty mapping.
    const int flags = config.mode == "mmap_populated" ? MAP_SHARED | MAP_POPULATE : MAP_SHARED;
    map = static_cast<char*>(mmap(nullptr, file_size, PROT_READ, flags, fd.get(), 0));
    CHECK(map != MAP_FAILED);
    if (config.mode == "mmap_random") {
      // Turns off readahead on page faults, which otherwise reads neighbouring pages that random
      // reads never use.
      CHECK_EQ(madvise(map, file_size, MADV_RANDOM), 0);
    }
  }
  const auto reads = static_cast<size_t>(absl::GetFlag(FLAGS_reads_per_thread));
  std::vector<ThreadResult> results(static_cast<size_t>(config.threads));
  std::vector<std::thread> workers;
  const auto start = Clock::now();
  for (int t = 0; t < config.threads; ++t) {
    workers.emplace_back([&, t] {
      const std::vector<uint64_t> offsets =
          Offsets(static_cast<uint64_t>(1000 + t), reads, file_size, config.block);
      auto& result = results[static_cast<size_t>(t)];
      if (config.mode == "pread") {
        result = ReadWithPread(fd.get(), offsets, config.block);
      } else if (config.mode == "uring") {
        result = ReadWithUring(fd.get(), offsets, config.block,
                               static_cast<unsigned>(absl::GetFlag(FLAGS_queue_depth)));
      } else {
        result = ReadWithMmap(map, offsets, config.block);
      }
    });
  }
  for (std::thread& worker : workers) {
    worker.join();
  }
  const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
  if (map != nullptr) {
    munmap(map, file_size);
  }
  std::vector<double> latencies;
  uint64_t checksum = 0;
  for (ThreadResult& result : results) {
    latencies.insert(latencies.end(), result.latencies_us.begin(), result.latencies_us.end());
    checksum += result.checksum;
  }
  const double ops = static_cast<double>(latencies.size());
  absl::PrintF("%-12s %6d %3d %-4s %12.0f %10.1f %10.1f %10.1f  %016x\n", config.mode, config.block,
               config.threads, config.cold ? "cold" : "warm", ops / seconds,
               ops * static_cast<double>(config.block) / seconds / (1 << 20),
               Percentile(latencies, 0.5), Percentile(latencies, 0.99), checksum);
}

}  // namespace

int main(int argc, char** argv) {
  absl::ParseCommandLine(argc, argv);
  const std::string path = absl::GetFlag(FLAGS_file);
  CHECK(!path.empty()) << "--file is required";
  const uint64_t file_size = static_cast<uint64_t>(absl::GetFlag(FLAGS_file_mb)) << 20;
  EnsureFile(path, file_size);
  absl::PrintF("%-12s %6s %3s %-4s %12s %10s %10s %10s  %s\n", "mode", "block", "thr", "cache",
               "reads/s", "MiB/s", "p50_us", "p99_us", "checksum");
  for (const bool cold : {true, false}) {
    for (const std::string_view threads : absl::StrSplit(absl::GetFlag(FLAGS_threads), ',')) {
      for (const std::string_view block : absl::StrSplit(absl::GetFlag(FLAGS_blocks), ',')) {
        for (const std::string_view mode : absl::StrSplit(absl::GetFlag(FLAGS_modes), ',')) {
          size_t block_bytes = 0;
          int thread_count = 0;
          CHECK(absl::SimpleAtoi(block, &block_bytes)) << block;
          CHECK(absl::SimpleAtoi(threads, &thread_count)) << threads;
          Run({.mode = std::string(mode),
               .block = block_bytes,
               .threads = thread_count,
               .cold = cold},
              path, file_size);
        }
      }
    }
  }
  return 0;
}
