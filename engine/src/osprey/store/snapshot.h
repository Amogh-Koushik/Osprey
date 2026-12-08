#ifndef OSPREY_STORE_SNAPSHOT_H_
#define OSPREY_STORE_SNAPSHOT_H_

#include <list>

#include "osprey/store/dbformat.h"

namespace osprey::store {

// A fixed view of the database: reads through it ignore every write with a higher sequence, and
// compaction keeps what it needs until Db::ReleaseSnapshot. Created only by Db::GetSnapshot.
class Snapshot {
 public:
  Snapshot(const Snapshot&) = delete;
  Snapshot& operator=(const Snapshot&) = delete;
  Snapshot(Snapshot&&) = delete;
  Snapshot& operator=(Snapshot&&) = delete;
  ~Snapshot() = default;

  [[nodiscard]] SequenceNumber Sequence() const { return sequence_; }

 private:
  friend class Db;

  Snapshot(SequenceNumber sequence, std::list<SequenceNumber>::iterator position)
      : sequence_(sequence), position_(position) {}

  SequenceNumber sequence_;
  // Where this snapshot's sequence sits in the Db's list, so release is O(1).
  std::list<SequenceNumber>::iterator position_;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_SNAPSHOT_H_
