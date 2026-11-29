#include "osprey/store/write_batch.h"

#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace osprey::store {
namespace {

using Record = std::tuple<ValueType, std::string, std::string>;

std::vector<Record> Records(const WriteBatch& batch) {
  std::vector<Record> records;
  const absl::Status status =
      batch.ForEach([&](ValueType type, std::string_view key, std::string_view value) {
        records.emplace_back(type, std::string(key), std::string(value));
      });
  EXPECT_TRUE(status.ok()) << status;
  return records;
}

TEST(WriteBatchTest, RecordsPutsAndDeletesInOrder) {
  WriteBatch batch;
  batch.Put("a", "1");
  batch.Delete("b");
  batch.Put("c", std::string(300, 'x'));
  EXPECT_EQ(batch.Count(), 3U);
  EXPECT_THAT(Records(batch),
              testing::ElementsAre(Record{ValueType::kValue, "a", "1"},
                                   Record{ValueType::kDeletion, "b", ""},
                                   Record{ValueType::kValue, "c", std::string(300, 'x')}));
}

TEST(WriteBatchTest, CarriesItsSequenceNumberAndRoundTripsThroughItsContents) {
  WriteBatch batch;
  batch.Put("k", "v");
  batch.SetSequence(12345);
  absl::StatusOr<WriteBatch> copy = WriteBatch::FromContents(std::string(batch.Contents()));
  ASSERT_TRUE(copy.ok()) << copy.status();
  EXPECT_EQ(copy->Sequence(), 12345U);
  EXPECT_EQ(Records(*copy), Records(batch));
}

TEST(WriteBatchTest, AppendingABatchKeepsTheFirstSequenceAndAddsTheRecords) {
  WriteBatch first;
  first.Put("a", "1");
  first.SetSequence(7);
  WriteBatch second;
  second.Delete("b");
  first.Append(second);
  EXPECT_EQ(first.Sequence(), 7U);
  EXPECT_EQ(first.Count(), 2U);
}

TEST(WriteBatchTest, RejectsContentsShorterThanTheHeader) {
  EXPECT_EQ(WriteBatch::FromContents("short").status().code(), absl::StatusCode::kDataLoss);
}

TEST(WriteBatchTest, RejectsACountThatDoesNotMatchTheRecords) {
  WriteBatch batch;
  batch.Put("a", "1");
  std::string contents(batch.Contents());
  contents[8] = 2;  // the count, a little-endian fixed32 after the 8-byte sequence
  EXPECT_EQ(WriteBatch::FromContents(contents).status().code(), absl::StatusCode::kDataLoss);
}

TEST(WriteBatchTest, RejectsAnUnknownRecordType) {
  WriteBatch batch;
  batch.Put("a", "1");
  std::string contents(batch.Contents());
  contents[12] = 9;  // the first record's type byte
  EXPECT_EQ(WriteBatch::FromContents(contents).status().code(), absl::StatusCode::kDataLoss);
}

TEST(WriteBatchTest, RejectsATruncatedRecord) {
  WriteBatch batch;
  batch.Put("key", "value");
  const std::string contents(batch.Contents());
  EXPECT_EQ(WriteBatch::FromContents(contents.substr(0, contents.size() - 1)).status().code(),
            absl::StatusCode::kDataLoss);
}

}  // namespace
}  // namespace osprey::store
