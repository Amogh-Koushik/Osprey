#include <charconv>
#include <cstdint>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "osprey/store/db.h"
#include "osprey/store/fault_injection_env.h"
#include "osprey/store/mem_env.h"
#include "osprey/store/options.h"
#include "osprey/store/write_batch.h"
#include "test_util.h"

namespace osprey::store {
namespace {

using Model = std::map<std::string, std::string>;

// Written by every operation in the same batch as its records, so the recovered value says
// exactly which prefix of the operations survived.
constexpr std::string_view kLastKey = "__last";

struct Record {
  bool put = true;
  std::string key;
  std::string value;
};

struct Operation {
  uint64_t number = 0;
  std::vector<Record> records;
};

void Apply(const Operation& op, Model& model) {
  for (const Record& record : op.records) {
    if (record.put) {
      model[record.key] = record.value;
    } else {
      model.erase(record.key);
    }
  }
  model[std::string(kLastKey)] = std::to_string(op.number);
}

Operation RandomOperation(std::mt19937_64& random, uint64_t number) {
  Operation op{.number = number, .records = {}};
  const uint64_t records = 1 + (random() % 3);
  for (uint64_t i = 0; i < records; ++i) {
    Record record;
    record.key = "key" + std::to_string(random() % 2000);
    record.put = random() % 4 != 0;
    if (record.put) {
      record.value = RandomValue(random, 20 + (random() % 150));
    }
    op.records.push_back(std::move(record));
  }
  return op;
}

absl::Status WriteOperation(Db& db, const Operation& op, bool sync) {
  WriteBatch batch;
  for (const Record& record : op.records) {
    if (record.put) {
      batch.Put(record.key, record.value);
    } else {
      batch.Delete(record.key);
    }
  }
  batch.Put(kLastKey, std::to_string(op.number));
  return db.Write(WriteOptions{.sync = sync}, &batch);
}

uint64_t RecoveredLast(Db& db) {
  absl::StatusOr<std::string> last = db.Get(ReadOptions{}, kLastKey);
  if (absl::IsNotFound(last.status())) {
    return 0;
  }
  EXPECT_TRUE(last.ok()) << last.status();
  uint64_t number = 0;
  if (last.ok()) {
    const auto [end, error] = std::from_chars(last->data(), last->data() + last->size(), number);
    EXPECT_TRUE(error == std::errc() && end == last->data() + last->size()) << *last;
  }
  return number;
}

// Every cycle opens the database, checks that it recovered to the state after some operation k
// with k at least the last acknowledged synced operation, runs random operations, and loses
// power at a random point. Background flushes and compactions are cut off along the way.
TEST(CrashTest, EverySyncedWriteSurvivesAndRecoveryIsAPrefixOfTheWrites) {
  const uint64_t seed = EnvOr("OSPREY_TEST_SEED", 41);
  const uint64_t cycles = EnvOr("OSPREY_CRASH_CYCLES", 200);
  SCOPED_TRACE(testing::Message() << "seed " << seed << " (rerun with OSPREY_TEST_SEED)");
  std::mt19937_64 random(seed);
  MemEnv base;
  ASSERT_TRUE(base.CreateDir("/data").ok());
  FaultInjectionEnv env(&base);
  // The state after the last operation known to be durable, and the operations issued since.
  Model durable;
  uint64_t durable_number = 0;
  std::vector<Operation> pending;
  uint64_t next_number = 1;
  for (uint64_t cycle = 0; cycle < cycles; ++cycle) {
    SCOPED_TRACE(testing::Message() << "cycle " << cycle);
    absl::StatusOr<std::unique_ptr<Db>> db = Db::Open(SmallDbOptions(&env), "/data/db");
    ASSERT_TRUE(db.ok()) << db.status();
    const uint64_t survived = RecoveredLast(**db);
    ASSERT_GE(survived, durable_number) << "a synced write was lost";
    ASSERT_LT(survived, next_number);
    for (const Operation& op : pending) {
      if (op.number <= survived) {
        Apply(op, durable);
      }
    }
    pending.clear();
    durable_number = survived;
    ASSERT_EQ(ScanAll(**db), durable)
        << "recovered state is not the state after operation " << survived;
    Model live = durable;
    const uint64_t operations = 1 + (random() % 400);
    for (uint64_t i = 0; i < operations; ++i) {
      const Operation op = RandomOperation(random, next_number++);
      const bool sync = random() % 10 == 0;
      ASSERT_TRUE(WriteOperation(**db, op, sync).ok());
      Apply(op, live);
      if (sync) {
        // A synced write makes every earlier one durable too: the logs hold a prefix.
        durable = live;
        durable_number = op.number;
        pending.clear();
      } else {
        pending.push_back(op);
      }
      if (random() % 5 == 0) {
        const std::string key = "key" + std::to_string(random() % 2000);
        absl::StatusOr<std::string> value = (*db)->Get(ReadOptions{}, key);
        auto expected = live.find(key);
        if (expected == live.end()) {
          ASSERT_TRUE(absl::IsNotFound(value.status())) << key << ": " << value.status();
        } else {
          ASSERT_TRUE(value.ok()) << key << ": " << value.status();
          ASSERT_EQ(*value, expected->second) << key;
        }
      }
    }
    env.SimulateCrash();
    db->reset();
    env.Reboot();
  }
}

}  // namespace
}  // namespace osprey::store
