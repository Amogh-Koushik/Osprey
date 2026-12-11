#include "osprey/index/segment.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/crc/crc32c.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "osprey/base/coding.h"
#include "osprey/index/block_source.h"
#include "osprey/index/bm25.h"
#include "osprey/index/dictionary.h"
#include "osprey/index/postings.h"
#include "osprey/index/segment_format.h"
#include "osprey/index/stored.h"
#include "osprey/store/env.h"
#include "osprey/text/analyzer.h"
#include "osprey/v1/segment.pb.h"

namespace osprey::index {
namespace {

constexpr size_t kChecksumChunk = 1 << 20;

std::string PathOf(const std::string& dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

absl::StatusOr<std::string> ReadWholeFile(store::Env& env, const std::string& path) {
  absl::StatusOr<uint64_t> size = env.GetFileSize(path);
  if (!size.ok()) {
    return size.status();
  }
  absl::StatusOr<std::unique_ptr<store::RandomAccessFile>> file = env.NewRandomAccessFile(path);
  if (!file.ok()) {
    return file.status();
  }
  std::string contents(*size, '\0');
  absl::StatusOr<std::string_view> read = (*file)->Read(0, *size, contents.data());
  if (!read.ok()) {
    return read.status();
  }
  if (read->size() != *size) {
    return absl::DataLossError(absl::StrCat("short read of ", path));
  }
  if (read->data() != contents.data()) {
    contents.assign(*read);
  }
  return contents;
}

absl::StatusOr<uint32_t> FileCrc32c(store::Env& env, const std::string& path, uint64_t size) {
  absl::StatusOr<std::unique_ptr<store::RandomAccessFile>> file = env.NewRandomAccessFile(path);
  if (!file.ok()) {
    return file.status();
  }
  std::string chunk(kChecksumChunk, '\0');
  absl::crc32c_t crc{0};
  for (uint64_t offset = 0; offset < size; offset += kChecksumChunk) {
    const size_t n = static_cast<size_t>(std::min<uint64_t>(kChecksumChunk, size - offset));
    absl::StatusOr<std::string_view> read = (*file)->Read(offset, n, chunk.data());
    if (!read.ok()) {
      return read.status();
    }
    if (read->size() != n) {
      return absl::DataLossError(absl::StrCat("short read of ", path));
    }
    crc = absl::ExtendCrc32c(crc, *read);
  }
  return static_cast<uint32_t>(crc);
}

absl::StatusOr<std::unique_ptr<BlockSource>> OpenSource(store::Env& env, const std::string& path,
                                                        IoMode io) {
  if (io == IoMode::kMmap) {
    absl::StatusOr<std::unique_ptr<MmapSource>> source = MmapSource::Open(path);
    if (!source.ok()) {
      return source.status();
    }
    return std::unique_ptr<BlockSource>(*std::move(source));
  }
  absl::StatusOr<std::unique_ptr<PreadSource>> source = PreadSource::Open(env, path);
  if (!source.ok()) {
    return source.status();
  }
  return std::unique_ptr<BlockSource>(*std::move(source));
}

}  // namespace

absl::StatusOr<std::unique_ptr<Segment>> Segment::Open(store::Env& env, const std::string& dir,
                                                       const SegmentOptions& options) {
  std::unique_ptr<Segment> segment(new Segment());
  // Each step relies on the one before, so the first failure ends the open.
  if (absl::Status status = segment->LoadMeta(env, dir); !status.ok()) {
    return status;
  }
  if (absl::Status status = segment->CheckFiles(env, dir, options); !status.ok()) {
    return status;
  }
  if (absl::Status status = segment->LoadInMemoryParts(env, dir); !status.ok()) {
    return status;
  }
  if (absl::Status status = segment->OpenSources(env, dir, options.io); !status.ok()) {
    return status;
  }
  return segment;
}

absl::Status Segment::LoadMeta(store::Env& env, const std::string& dir) {
  absl::StatusOr<std::string> bytes = ReadWholeFile(env, PathOf(dir, kMetaFile));
  if (!bytes.ok()) {
    return bytes.status();
  }
  if (!meta_.ParseFromString(*bytes)) {
    return absl::DataLossError(absl::StrCat(dir, ": meta.pb does not parse"));
  }
  if (meta_.format_version() != kSegmentFormatVersion) {
    return absl::FailedPreconditionError(absl::StrCat(
        dir, ": segment format ", meta_.format_version(), ", expected ", kSegmentFormatVersion));
  }
  if (meta_.analyzer_version() != text::kAnalyzerVersion) {
    return absl::FailedPreconditionError(absl::StrCat(dir, ": built with analyzer version ",
                                                      meta_.analyzer_version(), ", this build has ",
                                                      text::kAnalyzerVersion));
  }
  if (meta_.fields_size() != kFieldCount ||
      (meta_.document_count() > 0 && meta_.global_document_count() == 0)) {
    return absl::DataLossError(absl::StrCat(dir, ": meta.pb statistics are inconsistent"));
  }
  return absl::OkStatus();
}

absl::Status Segment::CheckFiles(store::Env& env, const std::string& dir,
                                 const SegmentOptions& options) {
  for (const std::string_view name : {kTermsIndexFile, kTermsDictFile, kPostingsFile,
                                      kPositionsFile, kNormsFile, kStoredFile, kDocmapFile}) {
    const auto entry = std::ranges::find_if(
        meta_.files(), [&](const v1::SegmentFile& file) { return file.name() == name; });
    if (entry == meta_.files().end()) {
      return absl::DataLossError(absl::StrCat(dir, ": meta.pb does not list ", name));
    }
    const std::string path = PathOf(dir, name);
    absl::StatusOr<uint64_t> size = env.GetFileSize(path);
    if (!size.ok()) {
      return size.status();
    }
    if (*size != entry->size()) {
      return absl::DataLossError(
          absl::StrCat(path, " is ", *size, " bytes; meta.pb says ", entry->size()));
    }
    if (!options.verify_checksums) {
      continue;
    }
    absl::StatusOr<uint32_t> crc = FileCrc32c(env, path, *size);
    if (!crc.ok()) {
      return crc.status();
    }
    if (*crc != entry->crc32c()) {
      return absl::DataLossError(absl::StrCat(path, " fails its checksum"));
    }
  }
  return absl::OkStatus();
}

absl::Status Segment::LoadInMemoryParts(store::Env& env, const std::string& dir) {
  absl::StatusOr<std::string> terms_index = ReadWholeFile(env, PathOf(dir, kTermsIndexFile));
  absl::StatusOr<std::string> terms_dict = ReadWholeFile(env, PathOf(dir, kTermsDictFile));
  absl::StatusOr<std::string> norms = ReadWholeFile(env, PathOf(dir, kNormsFile));
  absl::StatusOr<std::string> docmap = ReadWholeFile(env, PathOf(dir, kDocmapFile));
  for (const auto* file : {&terms_index, &terms_dict, &norms, &docmap}) {
    if (!file->ok()) {
      return file->status();
    }
  }
  const uint64_t documents = meta_.document_count();
  if (norms->size() != documents * kFieldCount || docmap->size() != documents * 8) {
    return absl::DataLossError(absl::StrCat(dir, ": norms or docmap size disagrees with meta.pb"));
  }
  terms_dict_ = *std::move(terms_dict);
  absl::StatusOr<Dictionary> dictionary = Dictionary::Open(terms_dict_, *terms_index);
  if (!dictionary.ok()) {
    return dictionary.status();
  }
  dictionary_ = std::make_unique<Dictionary>(*std::move(dictionary));
  norms_.assign(norms->begin(), norms->end());
  docmap_.resize(documents);
  for (uint64_t doc = 0; doc < documents; ++doc) {
    docmap_[doc] = DecodeFixed64(docmap->data() + (8 * doc));
  }
  for (size_t field = 0; field < kFieldCount; ++field) {
    const double global_documents =
        static_cast<double>(std::max<uint64_t>(meta_.global_document_count(), 1));
    const double average = std::max(
        1.0, static_cast<double>(meta_.fields(static_cast<int>(field)).global_total_length()) /
                 global_documents);
    scorers_.emplace_back(Bm25Params{.k1 = meta_.bm25_k1(), .b = meta_.bm25_b()},
                          meta_.global_document_count(), average);
  }
  return absl::OkStatus();
}

absl::Status Segment::OpenSources(store::Env& env, const std::string& dir, IoMode io) {
  absl::StatusOr<std::unique_ptr<BlockSource>> postings =
      OpenSource(env, PathOf(dir, kPostingsFile), io);
  absl::StatusOr<std::unique_ptr<BlockSource>> positions =
      OpenSource(env, PathOf(dir, kPositionsFile), io);
  absl::StatusOr<std::unique_ptr<BlockSource>> stored =
      OpenSource(env, PathOf(dir, kStoredFile), io);
  for (const auto* source : {&postings, &positions, &stored}) {
    if (!source->ok()) {
      return source->status();
    }
  }
  postings_ = *std::move(postings);
  positions_ = *std::move(positions);
  stored_source_ = *std::move(stored);
  absl::StatusOr<StoredReader> reader = StoredReader::Open(*stored_source_);
  if (!reader.ok()) {
    return reader.status();
  }
  if (reader->Documents() != meta_.document_count()) {
    return absl::DataLossError(absl::StrCat(dir, ": stored document count disagrees with meta.pb"));
  }
  stored_ = std::make_unique<StoredReader>(*std::move(reader));
  return absl::OkStatus();
}

std::span<const uint8_t> Segment::Norms(Field field) const {
  return std::span(norms_).subspan(static_cast<size_t>(field) * Documents(), Documents());
}

absl::StatusOr<std::optional<TermInfo>> Segment::FindTerm(Field field,
                                                          std::string_view term) const {
  return dictionary_->Find(FieldKey(field, term));
}

absl::StatusOr<std::unique_ptr<TermPostings>> Segment::OpenPostings(const TermInfo& info,
                                                                    bool with_positions) const {
  auto postings = std::make_unique<TermPostings>();
  absl::StatusOr<std::string_view> doc_bytes =
      postings_->Read(info.postings_offset, info.postings_bytes, postings->doc_bytes_);
  if (!doc_bytes.ok()) {
    return doc_bytes.status();
  }
  std::string_view pos_bytes;
  if (with_positions) {
    absl::StatusOr<std::string_view> read =
        positions_->Read(info.positions_offset, info.positions_bytes, postings->pos_bytes_);
    if (!read.ok()) {
      return read.status();
    }
    pos_bytes = *read;
  }
  postings->cursor_ =
      std::make_unique<PostingsCursor>(*doc_bytes, pos_bytes, info.doc_freq, info.max_score);
  return postings;
}

absl::StatusOr<StoredDocument> Segment::Stored(uint32_t doc) const { return stored_->Get(doc); }

}  // namespace osprey::index
