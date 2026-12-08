#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/env.h"
#include "osprey/store/log_reader.h"
#include "osprey/store/log_writer.h"
#include "osprey/store/mem_env.h"

namespace osprey::store {
namespace {

class LogTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(env_.CreateDir("/db").ok()); }

  // Writes the records and returns the file size after each one.
  std::vector<uint64_t> Write(const std::vector<std::string>& records) {
    absl::StatusOr<std::unique_ptr<WritableFile>> file = env_.NewWritableFile(log_path_);
    EXPECT_TRUE(file.ok());
    LogWriter writer(*std::move(file));
    std::vector<uint64_t> ends;
    for (const std::string& record : records) {
      EXPECT_TRUE(writer.AddRecord(record).ok());
      ends.push_back(*env_.GetFileSize(log_path_));
    }
    EXPECT_TRUE(writer.Close().ok());
    return ends;
  }

  struct ReadResult {
    std::vector<std::string> records;
    uint64_t valid_end;
    bool torn;
    bool damaged;
  };

  ReadResult ReadAll() {
    absl::StatusOr<std::unique_ptr<SequentialFile>> file = env_.NewSequentialFile(log_path_);
    EXPECT_TRUE(file.ok());
    LogReader reader(*std::move(file));
    ReadResult result{.records = {}, .valid_end = 0, .torn = false, .damaged = false};
    while (true) {
      absl::StatusOr<std::optional<std::string>> record = reader.ReadRecord();
      EXPECT_TRUE(record.ok()) << record.status();
      if (!record->has_value()) {
        break;
      }
      result.records.push_back(**record);
    }
    result.valid_end = reader.ValidEndOffset();
    result.torn = reader.TailWasTorn();
    result.damaged = reader.FoundDamage();
    return result;
  }

  // Replaces the log with `edit` applied to its bytes.
  template <typename Edit>
  void Rewrite(Edit edit) {
    const uint64_t size = *env_.GetFileSize(log_path_);
    absl::StatusOr<std::unique_ptr<RandomAccessFile>> in = env_.NewRandomAccessFile(log_path_);
    ASSERT_TRUE(in.ok());
    std::string bytes(size, '\0');
    bytes = std::string(*(*in)->Read(0, size, bytes.data()));
    edit(bytes);
    absl::StatusOr<std::unique_ptr<WritableFile>> out = env_.NewWritableFile(log_path_);
    ASSERT_TRUE(out.ok());
    ASSERT_TRUE((*out)->Append(bytes).ok());
  }

  const std::string log_path_ = "/db/000001.log";
  MemEnv env_;
};

TEST_F(LogTest, ReadsBackEveryRecordInOrder) {
  const std::vector<std::string> records = {"first", "", std::string(100000, 'z'), "last"};
  const std::vector<uint64_t> ends = Write(records);
  const ReadResult read = ReadAll();
  EXPECT_EQ(read.records, records);
  EXPECT_EQ(read.valid_end, ends.back());
  EXPECT_FALSE(read.torn);
}

TEST_F(LogTest, AnEmptyLogHasNoRecordsAndNoTornTail) {
  Write({});
  const ReadResult read = ReadAll();
  EXPECT_TRUE(read.records.empty());
  EXPECT_EQ(read.valid_end, 0U);
  EXPECT_FALSE(read.torn);
}

TEST_F(LogTest, ATailCutAtAnyByteYieldsTheEarlierRecordsAndTheirEnd) {
  const std::vector<uint64_t> ends = Write({"one", "two", "a third record"});
  for (uint64_t cut = ends[1] + 1; cut < ends[2]; ++cut) {
    Write({"one", "two", "a third record"});
    ASSERT_TRUE(env_.TruncateFile(log_path_, cut).ok());
    const ReadResult read = ReadAll();
    EXPECT_EQ(read.records, (std::vector<std::string>{"one", "two"})) << cut;
    EXPECT_EQ(read.valid_end, ends[1]) << cut;
    EXPECT_TRUE(read.torn) << cut;
  }
}

TEST_F(LogTest, AFlippedByteStopsReadingAtTheDamagedRecord) {
  const std::vector<uint64_t> ends = Write({"one", "two", "three"});
  absl::StatusOr<std::unique_ptr<RandomAccessFile>> file = env_.NewRandomAccessFile(log_path_);
  std::string bytes(ends.back(), '\0');
  bytes = std::string(*(*file)->Read(0, bytes.size(), bytes.data()));
  bytes[ends[0] + 10] ^= 0x01;  // inside the payload of "two"
  absl::StatusOr<std::unique_ptr<WritableFile>> out = env_.NewWritableFile(log_path_);
  ASSERT_TRUE((*out)->Append(bytes).ok());
  const ReadResult read = ReadAll();
  EXPECT_EQ(read.records, std::vector<std::string>{"one"});
  EXPECT_EQ(read.valid_end, ends[0]);
  EXPECT_TRUE(read.torn);
}

TEST_F(LogTest, AnImpossibleLengthIsTreatedAsDamageWithoutAllocatingIt) {
  absl::StatusOr<std::unique_ptr<WritableFile>> out = env_.NewWritableFile(log_path_);
  // checksum, then a length of 0xFFFFFFFF, then a type byte
  ASSERT_TRUE((*out)->Append(std::string("\0\0\0\0\xff\xff\xff\xff\x01", 9)).ok());
  const ReadResult read = ReadAll();
  EXPECT_TRUE(read.records.empty());
  EXPECT_EQ(read.valid_end, 0U);
  EXPECT_TRUE(read.torn);
}

TEST_F(LogTest, AFlippedByteInsideTheLogIsDamageNotATornTail) {
  const std::vector<uint64_t> ends = Write({"first", "second record", "third"});
  Rewrite([&](std::string& bytes) { bytes[ends[0] + 12] ^= 0x20; });
  const ReadResult read = ReadAll();
  EXPECT_EQ(read.records, std::vector<std::string>{"first"});
  EXPECT_EQ(read.valid_end, ends[0]);
  EXPECT_TRUE(read.torn);
  EXPECT_TRUE(read.damaged);
}

TEST_F(LogTest, AFlippedByteInTheLastRecordIsDamage) {
  const std::vector<uint64_t> ends = Write({"first", "last record"});
  Rewrite([&](std::string& bytes) { bytes[ends[1] - 1] ^= 0x01; });
  const ReadResult read = ReadAll();
  EXPECT_EQ(read.records, std::vector<std::string>{"first"});
  EXPECT_TRUE(read.damaged);
}

TEST_F(LogTest, ALastRecordCutShortIsTornButNotDamaged) {
  const std::vector<uint64_t> ends = Write({"first", "a record cut short by a crash"});
  Rewrite([&](std::string& bytes) { bytes.resize(ends[1] - 5); });
  const ReadResult read = ReadAll();
  EXPECT_EQ(read.records, std::vector<std::string>{"first"});
  EXPECT_TRUE(read.torn);
  EXPECT_FALSE(read.damaged);
}

TEST_F(LogTest, ZeroBytesAfterTheLastRecordAreTornButNotDamaged) {
  Write({"first", "second"});
  Rewrite([](std::string& bytes) { bytes.append(4096, '\0'); });
  const ReadResult read = ReadAll();
  EXPECT_EQ(read.records, (std::vector<std::string>{"first", "second"}));
  EXPECT_TRUE(read.torn);
  EXPECT_FALSE(read.damaged);
}

}  // namespace
}  // namespace osprey::store
