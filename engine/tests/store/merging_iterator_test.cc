#include "osprey/store/merging_iterator.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/iterator.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {
namespace {

bool InternalLess(const std::string& a, const std::string& b) {
  return InternalKeyComparator{}(a, b) < 0;
}

// An iterator over a sorted vector, for testing code written against InternalIterator.
class VectorIterator : public InternalIterator {
 public:
  explicit VectorIterator(std::vector<std::string> keys, absl::Status status = absl::OkStatus())
      : keys_(std::move(keys)), index_(keys_.size()), status_(std::move(status)) {}

  [[nodiscard]] bool Valid() const override { return status_.ok() && index_ < keys_.size(); }
  void SeekToFirst() override { index_ = 0; }
  void SeekToLast() override { index_ = keys_.empty() ? keys_.size() : keys_.size() - 1; }
  void Seek(std::string_view target) override {
    index_ = static_cast<size_t>(
        std::ranges::lower_bound(keys_, std::string(target), InternalLess) - keys_.begin());
  }
  void Next() override { ++index_; }
  void Prev() override { index_ = index_ == 0 ? keys_.size() : index_ - 1; }
  [[nodiscard]] std::string_view Key() const override { return keys_[index_]; }
  [[nodiscard]] std::string_view Value() const override { return keys_[index_]; }
  [[nodiscard]] absl::Status ReadStatus() const override { return status_; }

 private:
  std::vector<std::string> keys_;
  // Like every iterator, not valid until positioned.
  size_t index_;
  absl::Status status_;
};

std::string Key(int user, SequenceNumber sequence) {
  std::string out;
  AppendInternalKey("k" + std::to_string(10000 + user), sequence, ValueType::kValue, out);
  return out;
}

TEST(MergingIteratorTest, MatchesTheSortedUnionUnderRandomMovesInBothDirections) {
  // OSPREY_TEST_SEED reruns a failing seed exactly.
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read once before any thread starts.
  const char* fixed_seed = std::getenv("OSPREY_TEST_SEED");
  const uint64_t seed =
      fixed_seed != nullptr ? std::strtoull(fixed_seed, nullptr, 10) : std::random_device{}();
  SCOPED_TRACE(testing::Message() << "seed " << seed);
  std::mt19937_64 random(seed);
  std::vector<std::string> all;
  std::vector<std::unique_ptr<InternalIterator>> children;
  SequenceNumber sequence = 1;
  for (int child = 0; child < 5; ++child) {
    std::vector<std::string> keys;
    const int count = static_cast<int>(random() % 200);
    keys.reserve(count);
    for (int i = 0; i < count; ++i) {
      keys.push_back(Key(static_cast<int>(random() % 400), sequence++));
    }
    std::ranges::sort(keys, InternalLess);
    all.insert(all.end(), keys.begin(), keys.end());
    children.push_back(std::make_unique<VectorIterator>(std::move(keys)));
  }
  children.push_back(std::make_unique<VectorIterator>(std::vector<std::string>{}));
  std::ranges::sort(all, InternalLess);
  MergingIterator merged(std::move(children));
  VectorIterator model(all);
  for (int step = 0; step < 5000; ++step) {
    const uint64_t move = random() % 10;
    if (move == 0) {
      merged.SeekToFirst();
      model.SeekToFirst();
    } else if (move == 1) {
      merged.SeekToLast();
      model.SeekToLast();
    } else if (move == 2) {
      const std::string target = Key(static_cast<int>(random() % 420), random() % 1000);
      merged.Seek(target);
      model.Seek(target);
    } else if (merged.Valid() && move < 6) {
      merged.Next();
      model.Next();
    } else if (merged.Valid()) {
      merged.Prev();
      model.Prev();
    }
    ASSERT_EQ(merged.Valid(), model.Valid()) << "step " << step;
    if (merged.Valid()) {
      ASSERT_EQ(merged.Key(), model.Key()) << "step " << step;
    }
  }
}

TEST(MergingIteratorTest, AFailingChildStopsTheMergeWithItsError) {
  std::vector<std::unique_ptr<InternalIterator>> children;
  children.push_back(std::make_unique<VectorIterator>(std::vector<std::string>{Key(1, 1)}));
  children.push_back(std::make_unique<VectorIterator>(std::vector<std::string>{Key(2, 2)},
                                                      absl::DataLossError("damaged block")));
  MergingIterator merged(std::move(children));
  merged.SeekToFirst();
  EXPECT_FALSE(merged.Valid());
  EXPECT_EQ(merged.ReadStatus().code(), absl::StatusCode::kDataLoss);
}

TEST(MergingIteratorTest, AMergeOfNothingIsEmpty) {
  MergingIterator merged({});
  merged.SeekToFirst();
  EXPECT_FALSE(merged.Valid());
  EXPECT_TRUE(merged.ReadStatus().ok());
}

}  // namespace
}  // namespace osprey::store
