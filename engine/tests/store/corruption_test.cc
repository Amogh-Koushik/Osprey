#include <algorithm>
#include <charconv>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/db.h"
#include "osprey/store/env.h"
#include "osprey/store/filename.h"
#include "osprey/store/iterator.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/options.h"
#include "osprey/store/write_batch.h"
#include "test_util.h"

namespace osprey::store {
namespace {

using Model = std::map<std::string, std::string>;

constexpr std::string_view kDir = "/data/db";
constexpr std::string_view kLastKey = "__last";
constexpr uint64_t kKeySpace = 500;
constexpr uint64_t kOperations = 1500;

std::string Key(uint64_t i) { return "key" + std::to_string(i); }

// The operations, so the model can be rebuilt up to any surviving operation.
struct Operation {
  std::vector<std::pair<std::string, std::optional<std::string>>> records;
};

Model ModelAfter(const std::vector<Operation>& ops, uint64_t count) {
  Model model;
  for (uint64_t i = 0; i < count; ++i) {
    for (const auto& [key, value] : ops[i].records) {
      if (value.has_value()) {
        model[key] = *value;
      } else {
        model.erase(key);
      }
    }
    model[std::string(kLastKey)] = std::to_string(i + 1);
  }
  return model;
}

class CorruptionTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(env_.CreateDir("/data").ok());
    std::mt19937_64 random(EnvOr("OSPREY_TEST_SEED", 61));
    absl::StatusOr<std::unique_ptr<Db>> db = Db::Open(SmallDbOptions(&env_), std::string(kDir));
    ASSERT_TRUE(db.ok()) << db.status();
    for (uint64_t i = 0; i < kOperations; ++i) {
      Operation op;
      WriteBatch batch;
      for (uint64_t r = 0; r < 1 + (random() % 3); ++r) {
        const std::string key = Key(random() % kKeySpace);
        if (random() % 5 == 0) {
          batch.Delete(key);
          op.records.emplace_back(key, std::nullopt);
        } else {
          std::string value = RandomValue(random, 20 + (random() % 180));
          batch.Put(key, value);
          op.records.emplace_back(key, std::move(value));
        }
      }
      batch.Put(kLastKey, std::to_string(i + 1));
      ASSERT_TRUE((*db)->Write(WriteOptions{}, &batch).ok());
      ops_.push_back(std::move(op));
    }
    ASSERT_TRUE((*db)->WaitForIdle().ok());
    db->reset();
    absl::StatusOr<std::vector<std::string>> names = env_.GetChildren(std::string(kDir));
    ASSERT_TRUE(names.ok());
    for (const std::string& name : *names) {
      pristine_[name] = Read(name);
    }
  }

  [[nodiscard]] static std::string Path(const std::string& name) {
    return std::string(kDir) + "/" + name;
  }

  std::string Read(const std::string& name) {
    const uint64_t size = *env_.GetFileSize(Path(name));
    std::string bytes(size, '\0');
    absl::StatusOr<std::unique_ptr<RandomAccessFile>> file = env_.NewRandomAccessFile(Path(name));
    EXPECT_TRUE(file.ok());
    return std::string(*(*file)->Read(0, size, bytes.data()));
  }

  void Write(const std::string& name, const std::string& bytes) {
    absl::StatusOr<std::unique_ptr<WritableFile>> file = env_.NewWritableFile(Path(name));
    ASSERT_TRUE(file.ok());
    ASSERT_TRUE((*file)->Append(bytes).ok());
  }

  // Puts the directory back exactly as it was after the clean close.
  void Restore() {
    absl::StatusOr<std::vector<std::string>> names = env_.GetChildren(std::string(kDir));
    ASSERT_TRUE(names.ok());
    for (const std::string& name : *names) {
      ASSERT_TRUE(env_.RemoveFile(Path(name)).ok());
    }
    for (const auto& [name, bytes] : pristine_) {
      Write(name, bytes);
    }
  }

  // Every Get is either right or DataLoss; a scan that reports no error matches exactly.
  static void CheckReads(Db& db, const Model& expected) {
    for (uint64_t i = 0; i < kKeySpace; ++i) {
      absl::StatusOr<std::string> value = db.Get(ReadOptions{}, Key(i));
      if (absl::IsDataLoss(value.status())) {
        continue;
      }
      auto want = expected.find(Key(i));
      if (want == expected.end()) {
        ASSERT_TRUE(absl::IsNotFound(value.status())) << Key(i) << ": " << value.status();
      } else {
        ASSERT_TRUE(value.ok()) << Key(i) << ": " << value.status();
        ASSERT_EQ(*value, want->second) << Key(i);
      }
    }
    Model seen;
    const std::unique_ptr<InternalIterator> it = db.NewIterator(ReadOptions{});
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
      seen[std::string(it->Key())] = std::string(it->Value());
    }
    if (it->ReadStatus().ok()) {
      ASSERT_EQ(seen, expected);
    } else {
      ASSERT_TRUE(absl::IsDataLoss(it->ReadStatus())) << it->ReadStatus();
      for (const auto& [key, value] : seen) {
        auto want = expected.find(key);
        ASSERT_TRUE(want != expected.end() && want->second == value) << key;
      }
    }
  }

  // Flips one bit at `offset` of file `name`, opens the database and checks what it returns.
  void Trial(const std::string& name, FileType type, uint64_t offset, uint8_t bit) {
    SCOPED_TRACE(testing::Message() << name << " byte " << offset << " bit " << int{bit});
    std::string bytes = pristine_.at(name);
    bytes[offset] = static_cast<char>(bytes[offset] ^ (1U << bit));
    Write(name, bytes);
    {
      absl::StatusOr<std::unique_ptr<Db>> db = Db::Open(SmallDbOptions(&env_), std::string(kDir));
      if (!db.ok()) {
        const bool current_names_nothing =
            type == FileType::kCurrent && absl::IsNotFound(db.status());
        ASSERT_TRUE(absl::IsDataLoss(db.status()) || current_names_nothing) << db.status();
        ++refused_;
      } else {
        Model expected = ModelAfter(ops_, ops_.size());
        if (type == FileType::kLog) {
          // The last log keeps the writes before the damage: a prefix, never a mix.
          absl::StatusOr<std::string> last = (*db)->Get(ReadOptions{}, kLastKey);
          ASSERT_TRUE(last.ok()) << last.status();
          uint64_t survived = 0;
          std::from_chars(last->data(), last->data() + last->size(), survived);
          ASSERT_LE(survived, ops_.size());
          expected = ModelAfter(ops_, survived);
        }
        CheckReads(**db, expected);
        ++opened_;
      }
    }
    Restore();
  }

  MemEnv env_;
  std::vector<Operation> ops_;
  std::map<std::string, std::string> pristine_;
  int refused_ = 0;
  int opened_ = 0;
};

TEST_F(CorruptionTest, AFlippedBitInAnyFileGivesTheRightAnswerOrDataLossNeverWrongData) {
  std::mt19937_64 random(EnvOr("OSPREY_TEST_SEED", 61) + 1);
  const uint64_t per_file = EnvOr("OSPREY_CORRUPTION_TRIALS", 24);
  int files = 0;
  for (const auto& [name, bytes] : pristine_) {
    const std::optional<ParsedFileName> type = ParseFileName(name);
    if (!type.has_value() || type->type == FileType::kLock || bytes.empty()) {
      continue;
    }
    ++files;
    for (uint64_t trial = 0; trial < per_file; ++trial) {
      // A quarter of the table trials hit the footer and index at the end of the file.
      const bool tail = type->type == FileType::kTable && trial % 4 == 0;
      const uint64_t window = tail ? std::min<uint64_t>(bytes.size(), 128) : bytes.size();
      const uint64_t offset = bytes.size() - window + (random() % window);
      Trial(name, type->type, offset, static_cast<uint8_t>(random() % 8));
      if (HasFatalFailure()) {
        return;
      }
    }
  }
  EXPECT_GT(files, 3);
  // Both outcomes must occur, or the test is not reaching the checks it claims to make.
  EXPECT_GT(refused_, 0);
  EXPECT_GT(opened_, 0);
  RecordProperty("files", files);
  RecordProperty("refused", refused_);
  RecordProperty("opened", opened_);
}

}  // namespace
}  // namespace osprey::store
