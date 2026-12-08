#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/db.h"
#include "osprey/store/iterator.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/options.h"
#include "osprey/store/snapshot.h"
#include "osprey/store/write_batch.h"
#include "test_util.h"

namespace osprey::store {
namespace {

using Model = std::map<std::string, std::string>;

constexpr uint64_t kKeySpace = 5000;
constexpr size_t kMaxSnapshots = 3;

// Drives the store and a std::map with the same random operations and stops at the first
// difference. Every check is an ASSERT, so a failure names the operation that diverged.
class ModelRun {
 public:
  ModelRun(uint64_t seed, std::string dir) : random_(seed), dir_(std::move(dir)) {
    EXPECT_TRUE(env_.CreateDir("/data").ok());
    Reopen();
  }
  ModelRun(const ModelRun&) = delete;
  ModelRun& operator=(const ModelRun&) = delete;
  ModelRun(ModelRun&&) = delete;
  ModelRun& operator=(ModelRun&&) = delete;
  ~ModelRun() { ReleaseAll(); }

  void Step(uint64_t op) {
    const uint64_t roll = random_() % 1000;
    if (roll < 350) {
      Put();
    } else if (roll < 470) {
      Delete();
    } else if (roll < 570) {
      Batch();
    } else if (roll < 770) {
      CheckGet(model_, nullptr);
    } else if (roll < 850) {
      CheckGetAtSnapshot();
    } else if (roll < 960) {
      CheckWalk();
    } else if (roll < 965) {
      TakeSnapshot();
    } else if (roll < 975) {
      ReleaseOneSnapshot();
    } else if (roll < 976 && op % 3 == 0) {
      Reopen();
    }
  }

  void CheckEverything() {
    ASSERT_EQ(ScanAll(*db_), model_);
    for (const auto& [snapshot, model] : snapshots_) {
      ASSERT_EQ(ScanAll(*db_, snapshot), model);
    }
  }

 private:
  std::string RandomKey() { return "key" + std::to_string(random_() % kKeySpace); }

  void Put() {
    const std::string key = RandomKey();
    const std::string value = RandomValue(random_, 10 + (random_() % 90));
    ASSERT_TRUE(db_->Put(WriteOptions{}, key, value).ok());
    model_[key] = value;
  }

  void Delete() {
    const std::string key = RandomKey();
    ASSERT_TRUE(db_->Delete(WriteOptions{}, key).ok());
    model_.erase(key);
  }

  void Batch() {
    WriteBatch batch;
    Model after = model_;
    const uint64_t records = 1 + (random_() % 5);
    for (uint64_t i = 0; i < records; ++i) {
      const std::string key = RandomKey();
      if (random_() % 3 == 0) {
        batch.Delete(key);
        after.erase(key);
      } else {
        const std::string value = RandomValue(random_, 10 + (random_() % 50));
        batch.Put(key, value);
        after[key] = value;
      }
    }
    ASSERT_TRUE(db_->Write(WriteOptions{}, &batch).ok());
    model_ = std::move(after);
  }

  void CheckGet(const Model& model, const Snapshot* snapshot) {
    const std::string key = RandomKey();
    absl::StatusOr<std::string> value = db_->Get(ReadOptions{.snapshot = snapshot}, key);
    auto expected = model.find(key);
    if (expected == model.end()) {
      ASSERT_TRUE(absl::IsNotFound(value.status())) << key << ": " << value.status();
    } else {
      ASSERT_TRUE(value.ok()) << key << ": " << value.status();
      ASSERT_EQ(*value, expected->second) << key;
    }
  }

  void CheckGetAtSnapshot() {
    if (snapshots_.empty()) {
      return;
    }
    const auto& [snapshot, model] = snapshots_[random_() % snapshots_.size()];
    CheckGet(model, snapshot);
  }

  // Positions both the store's iterator and the model's at the same place, then walks them in
  // step for up to 20 entries in one direction.
  void CheckWalk() {
    const Snapshot* snapshot = nullptr;
    const Model* model = &model_;
    if (!snapshots_.empty() && random_() % 3 == 0) {
      const auto& chosen = snapshots_[random_() % snapshots_.size()];
      snapshot = chosen.first;
      model = &chosen.second;
    }
    const std::unique_ptr<InternalIterator> it =
        db_->NewIterator(ReadOptions{.snapshot = snapshot});
    auto expected = model->end();
    const uint64_t start = random_() % 10;
    if (start == 0) {
      it->SeekToFirst();
      expected = model->begin();
    } else if (start == 1) {
      it->SeekToLast();
      expected = model->empty() ? model->end() : std::prev(model->end());
    } else {
      const std::string target = RandomKey();
      it->Seek(target);
      expected = model->lower_bound(target);
    }
    const bool forward = random_() % 2 == 0;
    const uint64_t steps = 1 + (random_() % 20);
    for (uint64_t step = 0; step < steps; ++step) {
      if (expected == model->end()) {
        ASSERT_FALSE(it->Valid()) << "step " << step << " at " << it->Key();
        break;
      }
      ASSERT_TRUE(it->Valid()) << "step " << step << ", expected " << expected->first;
      ASSERT_EQ(it->Key(), expected->first) << "step " << step;
      ASSERT_EQ(it->Value(), expected->second) << "step " << step;
      if (forward) {
        ++expected;
        it->Next();
      } else if (expected == model->begin()) {
        it->Prev();
        ASSERT_FALSE(it->Valid()) << "moved before the first key";
        break;
      } else {
        --expected;
        it->Prev();
      }
    }
    ASSERT_TRUE(it->ReadStatus().ok()) << it->ReadStatus();
  }

  void TakeSnapshot() {
    if (snapshots_.size() < kMaxSnapshots) {
      snapshots_.emplace_back(db_->GetSnapshot(), model_);
    }
  }

  void ReleaseOneSnapshot() {
    if (snapshots_.empty()) {
      return;
    }
    const size_t index = random_() % snapshots_.size();
    db_->ReleaseSnapshot(snapshots_[index].first);
    snapshots_.erase(snapshots_.begin() + static_cast<std::ptrdiff_t>(index));
  }

  void ReleaseAll() {
    for (const auto& [snapshot, model] : snapshots_) {
      db_->ReleaseSnapshot(snapshot);
    }
    snapshots_.clear();
  }

  // Snapshots do not survive a restart, so they are released first.
  void Reopen() {
    if (db_ != nullptr) {
      ReleaseAll();
      db_.reset();
    }
    absl::StatusOr<std::unique_ptr<Db>> db = Db::Open(SmallDbOptions(&env_), dir_);
    ASSERT_TRUE(db.ok()) << db.status();
    db_ = *std::move(db);
  }

  std::mt19937_64 random_;
  std::string dir_;
  MemEnv env_;
  std::unique_ptr<Db> db_;
  Model model_;
  std::vector<std::pair<const Snapshot*, Model>> snapshots_;
};

// OSPREY_MODEL_SEEDS and OSPREY_MODEL_OPS scale the run up (the full check is 20 seeds of 1M
// operations); OSPREY_TEST_SEED reruns one seed.
TEST(ModelTest, TheStoreMatchesAMapUnderRandomOperations) {
  const uint64_t seeds = EnvOr("OSPREY_MODEL_SEEDS", 20);
  const uint64_t operations = EnvOr("OSPREY_MODEL_OPS", 10000);
  const std::optional<uint64_t> fixed_seed = EnvNumber("OSPREY_TEST_SEED");
  const uint64_t first_seed = fixed_seed.value_or(1000);
  const uint64_t seed_count = fixed_seed.has_value() ? 1 : seeds;
  for (uint64_t seed = first_seed; seed < first_seed + seed_count; ++seed) {
    SCOPED_TRACE(testing::Message()
                 << "seed " << seed << " (rerun with OSPREY_TEST_SEED=" << seed << ")");
    ModelRun run(seed, "/data/db");
    for (uint64_t op = 0; op < operations; ++op) {
      run.Step(op);
      if (testing::Test::HasFatalFailure()) {
        FAIL() << "diverged at operation " << op;
      }
      if (op % 50000 == 49999) {
        run.CheckEverything();
      }
    }
    run.CheckEverything();
    if (testing::Test::HasFatalFailure()) {
      return;
    }
  }
}

}  // namespace
}  // namespace osprey::store
