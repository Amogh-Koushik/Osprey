#ifndef OSPREY_INDEX_CIFF_H_
#define OSPREY_INDEX_CIFF_H_

#include <string_view>

#include "absl/status/status.h"
#include "osprey/index/segment.h"
#include "osprey/store/env.h"

namespace osprey::index {

// The CIFF version this exporter writes.
inline constexpr int kCiffVersion = 1;

// Writes the segment's text field as CIFF, so other engines (PISA, Anserini, Terrier) can load
// the same postings. Terms come in bytewise order and docids are the segment's local ids.
// Document lengths are the decoded norms, the lengths our BM25 scores with; the header's totals
// are the segment's exact length sum. Each DocRecord's collection_docid is the global key in
// decimal.
absl::Status ExportCiff(const Segment& segment, std::string_view description,
                        store::WritableFile& out);

}  // namespace osprey::index

#endif  // OSPREY_INDEX_CIFF_H_
