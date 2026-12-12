#include "osprey/index/shard_builder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <queue>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "osprey/base/coding.h"
#include "osprey/base/varint.h"
#include "osprey/index/postings_buffer.h"
#include "osprey/index/segment_format.h"
#include "osprey/index/segment_writer.h"
#include "osprey/store/env.h"

namespace osprey::index {
namespace {

constexpr size_t kRunReadBytes = 1 << 20;
constexpr size_t kRunWriteBytes = 1 << 20;

// A run file is a sequence of entries in increasing key order: a length-prefixed key and a
// length-prefixed payload. The payload is varint count, then per posting a varint doc-id delta
// (from the entry's previous posting; the first is absolute), varint freq, and freq varint
// position deltas.
void AppendRunEntry(std::string_view key, const TermPostingsData& postings, std::string& out) {
  std::string payload;
  AppendVarint64(postings.doc_ids.size(), payload);
  uint32_t previous = 0;
  size_t position = 0;
  for (size_t i = 0; i < postings.doc_ids.size(); ++i) {
    AppendVarint64(postings.doc_ids[i] - previous, payload);
    previous = postings.doc_ids[i];
    AppendVarint64(postings.freqs[i], payload);
    uint32_t previous_position = 0;
    for (uint32_t occurrence = 0; occurrence < postings.freqs[i]; ++occurrence) {
      const uint32_t value = postings.positions[position++];
      AppendVarint64(value - previous_position, payload);
      previous_position = value;
    }
  }
  AppendLengthPrefixed(key, out);
  AppendLengthPrefixed(payload, out);
}

bool DecodeRunPayload(std::string_view payload, TermPostingsData& out) {
  const std::optional<uint64_t> count = TryConsumeVarint64(payload);
  if (!count) {
    return false;
  }
  uint64_t doc = 0;
  for (uint64_t i = 0; i < *count; ++i) {
    const std::optional<uint64_t> delta = TryConsumeVarint64(payload);
    const std::optional<uint64_t> freq = TryConsumeVarint64(payload);
    if (!delta || !freq || *freq == 0 || *freq > payload.size()) {
      return false;
    }
    doc = i == 0 ? *delta : doc + *delta;
    out.doc_ids.push_back(static_cast<uint32_t>(doc));
    out.freqs.push_back(static_cast<uint32_t>(*freq));
    uint64_t position = 0;
    for (uint64_t occurrence = 0; occurrence < *freq; ++occurrence) {
      const std::optional<uint64_t> step = TryConsumeVarint64(payload);
      if (!step) {
        return false;
      }
      position += *step;
      out.positions.push_back(static_cast<uint32_t>(position));
    }
  }
  return payload.empty();
}

// Reads a run file's entries in order through a buffer of about 1 MiB.
class RunReader {
 public:
  static absl::StatusOr<RunReader> Open(store::Env& env, std::string path) {
    absl::StatusOr<std::unique_ptr<store::SequentialFile>> file = env.NewSequentialFile(path);
    if (!file.ok()) {
      return file.status();
    }
    return RunReader(*std::move(file), std::move(path));
  }

  // Reads the next entry; false at a clean end of the file.
  absl::StatusOr<bool> Next() {
    absl::StatusOr<bool> more = Ensure(1);
    if (!more.ok() || !*more) {
      return more;
    }
    absl::StatusOr<std::string_view> key = ReadLengthPrefixed();
    if (!key.ok()) {
      return key.status();
    }
    key_.assign(*key);
    absl::StatusOr<std::string_view> payload = ReadLengthPrefixed();
    if (!payload.ok()) {
      return payload.status();
    }
    payload_.assign(*payload);
    return true;
  }

  [[nodiscard]] const std::string& Key() const { return key_; }
  [[nodiscard]] const std::string& Payload() const { return payload_; }
  [[nodiscard]] const std::string& Path() const { return path_; }

 private:
  RunReader(std::unique_ptr<store::SequentialFile> file, std::string path)
      : file_(std::move(file)), path_(std::move(path)) {}

  // Makes at least n unread bytes available unless the file ends first.
  absl::StatusOr<bool> Ensure(size_t n) {
    while (buffer_.size() - pos_ < n && !eof_) {
      buffer_.erase(0, pos_);
      pos_ = 0;
      scratch_.resize(std::max(n, kRunReadBytes));
      absl::StatusOr<std::string_view> read = file_->Read(scratch_.size(), scratch_.data());
      if (!read.ok()) {
        return read.status();
      }
      eof_ = read->empty();
      buffer_.append(*read);
    }
    return buffer_.size() - pos_ >= n;
  }

  absl::StatusOr<std::string_view> ReadLengthPrefixed() {
    if (const absl::StatusOr<bool> ready = Ensure(kMaxVarint64Bytes); !ready.ok()) {
      return ready.status();
    }
    std::string_view input = std::string_view(buffer_).substr(pos_);
    const std::optional<uint64_t> length = TryConsumeVarint64(input);
    if (!length) {
      return Damaged();
    }
    pos_ = buffer_.size() - input.size();
    absl::StatusOr<bool> ready = Ensure(*length);
    if (!ready.ok()) {
      return ready.status();
    }
    if (!*ready) {
      return Damaged();
    }
    const std::string_view value = std::string_view(buffer_).substr(pos_, *length);
    pos_ += *length;
    return value;
  }

  [[nodiscard]] absl::Status Damaged() const {
    return absl::DataLossError(absl::StrCat("run file ", path_, " is damaged"));
  }

  std::unique_ptr<store::SequentialFile> file_;
  std::string path_;
  std::string buffer_;
  std::string scratch_;
  size_t pos_ = 0;
  bool eof_ = false;
  std::string key_;
  std::string payload_;
};

}  // namespace

absl::StatusOr<std::unique_ptr<ShardBuilder>> ShardBuilder::Create(store::Env& env, std::string dir,
                                                                   ShardBuildOptions options) {
  absl::StatusOr<PostingsBuffer> buffer = PostingsBuffer::Create();
  if (!buffer.ok()) {
    return buffer.status();
  }
  absl::StatusOr<std::unique_ptr<SegmentWriter>> writer =
      SegmentWriter::Create(env, dir, options.segment_id, options.bm25);
  if (!writer.ok()) {
    return writer.status();
  }
  return std::unique_ptr<ShardBuilder>(new ShardBuilder(&env, std::move(dir), std::move(options),
                                                        *std::move(buffer), *std::move(writer)));
}

std::string ShardBuilder::RunPath(size_t run) const {
  return absl::StrCat(dir_, "/run-", absl::Dec(run, absl::kZeroPad6));
}

absl::Status ShardBuilder::Add(uint64_t global_key, std::string_view title,
                               std::string_view section, std::string_view body) {
  const std::array<uint32_t, kFieldCount> lengths =
      buffer_.Add(writer_->Documents(), title, section, body);
  if (absl::Status status = writer_->AddDocument(global_key, lengths, title, body); !status.ok()) {
    return status;
  }
  return buffer_.MemoryBytes() >= options_.memory_budget_bytes ? SpillRun() : absl::OkStatus();
}

// Runs are temporary: a crash loses the build, which starts again, so they are not synced.
absl::Status ShardBuilder::SpillRun() {
  absl::StatusOr<std::unique_ptr<store::WritableFile>> file = env_->NewWritableFile(RunPath(runs_));
  if (!file.ok()) {
    return file.status();
  }
  std::string chunk;
  for (const auto* entry : buffer_.Sorted()) {
    doc_freqs_[entry->first] += entry->second.doc_ids.size();
    AppendRunEntry(entry->first, entry->second, chunk);
    if (chunk.size() >= kRunWriteBytes) {
      if (absl::Status status = (*file)->Append(chunk); !status.ok()) {
        return status;
      }
      chunk.clear();
    }
  }
  if (absl::Status status = (*file)->Append(chunk); !status.ok()) {
    return status;
  }
  if (absl::Status status = (*file)->Close(); !status.ok()) {
    return status;
  }
  buffer_.Clear();
  ++runs_;
  return absl::OkStatus();
}

absl::Status ShardBuilder::FinishDocuments() {
  return buffer_.Empty() ? absl::OkStatus() : SpillRun();
}

GlobalStatistics ShardBuilder::LocalStatistics(std::string id) const {
  GlobalStatistics stats{.id = std::move(id),
                         .documents = writer_->Documents(),
                         .total_lengths = {},
                         .doc_freqs = doc_freqs_};
  stats.total_lengths = writer_->TotalLengths();
  return stats;
}

// A k-way merge: a min-heap holds each run's current key, ties broken by run number. Runs cover
// increasing doc-id ranges, so a term's postings from run 0, then run 1, ... are already in
// doc order when concatenated.
absl::Status ShardBuilder::MergeRuns() {
  std::vector<RunReader> readers;
  for (size_t run = 0; run < runs_; ++run) {
    absl::StatusOr<RunReader> reader = RunReader::Open(*env_, RunPath(run));
    if (!reader.ok()) {
      return reader.status();
    }
    readers.push_back(*std::move(reader));
  }
  auto later = [&](size_t a, size_t b) {
    return readers[a].Key() != readers[b].Key() ? readers[a].Key() > readers[b].Key() : a > b;
  };
  std::priority_queue<size_t, std::vector<size_t>, decltype(later)> heap(later);
  auto advance = [&](size_t run) -> absl::Status {
    absl::StatusOr<bool> more = readers[run].Next();
    if (!more.ok()) {
      return more.status();
    }
    if (*more) {
      heap.push(run);
    }
    return absl::OkStatus();
  };
  for (size_t run = 0; run < readers.size(); ++run) {
    if (absl::Status status = advance(run); !status.ok()) {
      return status;
    }
  }
  TermPostingsData merged;
  while (!heap.empty()) {
    const std::string key = readers[heap.top()].Key();
    merged.doc_ids.clear();
    merged.freqs.clear();
    merged.positions.clear();
    while (!heap.empty() && readers[heap.top()].Key() == key) {
      const size_t run = heap.top();
      heap.pop();
      if (!DecodeRunPayload(readers[run].Payload(), merged)) {
        return absl::DataLossError(absl::StrCat("run file ", readers[run].Path(), " is damaged"));
      }
      if (absl::Status status = advance(run); !status.ok()) {
        return status;
      }
    }
    if (absl::Status status = writer_->AddTerm(key, merged.doc_ids, merged.freqs, merged.positions);
        !status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

absl::Status ShardBuilder::WriteSegment(const GlobalStatistics& global) {
  writer_->BeginTerms(global);
  if (absl::Status status = MergeRuns(); !status.ok()) {
    return status;
  }
  if (absl::Status status = writer_->Finish(); !status.ok()) {
    return status;
  }
  for (size_t run = 0; run < runs_; ++run) {
    if (absl::Status status = env_->RemoveFile(RunPath(run)); !status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

}  // namespace osprey::index
