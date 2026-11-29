#include "osprey/store/version_edit.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

std::string Key(std::string_view user_key, SequenceNumber sequence) {
  std::string out;
  AppendInternalKey(user_key, sequence, ValueType::kValue, out);
  return out;
}

TEST(VersionEditTest, RoundTripsEveryField) {
  VersionEdit edit;
  edit.log_number = 12;
  edit.next_file_number = 40;
  edit.last_sequence = 123456789;
  edit.compact_pointers.emplace_back(1, Key("m", 5));
  edit.deleted_files.emplace(0, 7);
  edit.deleted_files.emplace(2, 9);
  edit.new_files.emplace_back(
      1, FileMetaData{.number = 33, .size = 4096, .smallest = Key("a", 3), .largest = Key("z", 1)});
  std::string encoded;
  edit.EncodeTo(encoded);
  absl::StatusOr<VersionEdit> decoded = VersionEdit::Decode(encoded);
  ASSERT_TRUE(decoded.ok()) << decoded.status();
  EXPECT_EQ(*decoded, edit);
}

TEST(VersionEditTest, AnEmptyEditRoundTrips) {
  std::string encoded;
  VersionEdit{}.EncodeTo(encoded);
  absl::StatusOr<VersionEdit> decoded = VersionEdit::Decode(encoded);
  ASSERT_TRUE(decoded.ok());
  EXPECT_EQ(*decoded, VersionEdit{});
}

TEST(VersionEditTest, RejectsAnUnknownTag) {
  EXPECT_EQ(VersionEdit::Decode("\x63").status().code(), absl::StatusCode::kDataLoss);
}

TEST(VersionEditTest, RejectsATruncatedField) {
  VersionEdit edit;
  edit.new_files.emplace_back(
      0, FileMetaData{.number = 1, .size = 2, .smallest = Key("a", 1), .largest = Key("b", 1)});
  std::string encoded;
  edit.EncodeTo(encoded);
  encoded.pop_back();
  EXPECT_EQ(VersionEdit::Decode(encoded).status().code(), absl::StatusCode::kDataLoss);
}

TEST(VersionEditTest, RejectsALevelOutOfRange) {
  VersionEdit edit;
  edit.deleted_files.emplace(kNumLevels, 1);
  std::string encoded;
  edit.EncodeTo(encoded);
  EXPECT_EQ(VersionEdit::Decode(encoded).status().code(), absl::StatusCode::kDataLoss);
}

}  // namespace
}  // namespace osprey::store
