#include "osprey/index/ciff.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "ciff/ciff.pb.h"
#include "google/protobuf/message_lite.h"
#include "osprey/base/varint.h"
#include "osprey/index/bm25.h"
#include "osprey/index/dictionary.h"
#include "osprey/index/postings.h"
#include "osprey/index/segment.h"
#include "osprey/index/segment_format.h"
#include "osprey/store/env.h"

namespace osprey::index {
namespace {

// Large lists produce messages of many megabytes; smaller ones are batched to this size before
// each append, so the file sees few, large writes.
constexpr size_t kFlushBytes = size_t{1} << 20;

// Buffers length-delimited messages and appends them to the file.
class DelimitedWriter {
 public:
  explicit DelimitedWriter(store::WritableFile& out) : out_(&out) {}

  absl::Status Write(const google::protobuf::MessageLite& message) {
    AppendVarint64(message.ByteSizeLong(), buffer_);
    if (!message.AppendToString(&buffer_)) {
      return absl::InternalError("CIFF message failed to serialize");
    }
    return buffer_.size() >= kFlushBytes ? Flush() : absl::OkStatus();
  }

  absl::Status Flush() {
    absl::Status status = out_->Append(buffer_);
    buffer_.clear();
    return status;
  }

 private:
  store::WritableFile* out_;
  std::string buffer_;
};

absl::StatusOr<int32_t> CheckedInt32(uint64_t value, std::string_view what) {
  if (value > static_cast<uint64_t>(std::numeric_limits<int32_t>::max())) {
    return absl::OutOfRangeError(absl::StrCat(what, " ", value, " does not fit CIFF's int32"));
  }
  return static_cast<int32_t>(value);
}

absl::StatusOr<io::osirrc::ciff::Header> MakeHeader(const Segment& segment,
                                                    std::string_view description) {
  uint64_t terms = 0;
  absl::Status counted = segment.ForEachTerm([&](Field field, std::string_view, const TermInfo&) {
    terms += field == Field::kText ? 1 : 0;
    return true;
  });
  if (!counted.ok()) {
    return counted;
  }
  absl::StatusOr<int32_t> term_count = CheckedInt32(terms, "term count");
  if (!term_count.ok()) {
    return term_count.status();
  }
  const uint32_t documents = segment.Documents();
  const uint64_t total_length =
      segment.Meta().fields(static_cast<int>(Field::kText)).local_total_length();
  io::osirrc::ciff::Header header;
  header.set_version(kCiffVersion);
  header.set_num_postings_lists(*term_count);
  header.set_total_postings_lists(*term_count);
  header.set_num_docs(static_cast<int32_t>(documents));
  header.set_total_docs(static_cast<int32_t>(documents));
  header.set_total_terms_in_collection(static_cast<int64_t>(total_length));
  header.set_average_doclength(
      documents == 0 ? 0.0 : static_cast<double>(total_length) / static_cast<double>(documents));
  header.set_description(std::string(description));
  return header;
}

absl::StatusOr<io::osirrc::ciff::PostingsList> MakePostingsList(const Segment& segment,
                                                                std::string_view term,
                                                                const TermInfo& info) {
  absl::StatusOr<std::unique_ptr<TermPostings>> postings =
      segment.OpenPostings(info, /*with_positions=*/false);
  if (!postings.ok()) {
    return postings.status();
  }
  PostingsCursor& cursor = (*postings)->Cursor();
  io::osirrc::ciff::PostingsList list;
  list.set_term(std::string(term));
  list.set_df(info.doc_freq);
  list.mutable_postings()->Reserve(static_cast<int>(info.doc_freq));
  uint32_t previous = 0;
  int64_t cf = 0;
  for (; cursor.Doc() != kEndDoc; cursor.Next()) {
    io::osirrc::ciff::Posting* posting = list.add_postings();
    posting->set_docid(static_cast<int32_t>(cursor.Doc() - previous));
    posting->set_tf(static_cast<int32_t>(cursor.Freq()));
    previous = cursor.Doc();
    cf += cursor.Freq();
  }
  if (!cursor.Status().ok()) {
    return cursor.Status();
  }
  list.set_cf(cf);
  return list;
}

}  // namespace

absl::Status ExportCiff(const Segment& segment, std::string_view description,
                        store::WritableFile& out) {
  if (segment.Documents() > static_cast<uint32_t>(std::numeric_limits<int32_t>::max())) {
    return absl::OutOfRangeError("segment has more documents than CIFF's int32 docids allow");
  }
  absl::StatusOr<io::osirrc::ciff::Header> header = MakeHeader(segment, description);
  if (!header.ok()) {
    return header.status();
  }
  DelimitedWriter writer(out);
  if (absl::Status status = writer.Write(*header); !status.ok()) {
    return status;
  }
  absl::Status written = absl::OkStatus();
  absl::Status visited =
      segment.ForEachTerm([&](Field field, std::string_view term, const TermInfo& info) {
        if (field != Field::kText) {
          return true;
        }
        absl::StatusOr<io::osirrc::ciff::PostingsList> list = MakePostingsList(segment, term, info);
        written = list.ok() ? writer.Write(*list) : list.status();
        return written.ok();
      });
  if (!visited.ok()) {
    return visited;
  }
  if (!written.ok()) {
    return written;
  }
  const std::span<const uint8_t> norms = segment.Norms(Field::kText);
  for (uint32_t doc = 0; doc < segment.Documents(); ++doc) {
    io::osirrc::ciff::DocRecord record;
    record.set_docid(static_cast<int32_t>(doc));
    record.set_collection_docid(absl::StrCat(segment.GlobalKey(doc)));
    record.set_doclength(static_cast<int32_t>(DecodeNorm(norms[doc])));
    if (absl::Status status = writer.Write(record); !status.ok()) {
      return status;
    }
  }
  return writer.Flush();
}

}  // namespace osprey::index
