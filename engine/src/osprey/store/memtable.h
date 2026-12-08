#ifndef OSPREY_STORE_MEMTABLE_H_
#define OSPREY_STORE_MEMTABLE_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "osprey/base/arena.h"
#include "osprey/store/dbformat.h"
#include "osprey/store/skiplist.h"
#include "osprey/store/write_batch.h"

namespace osprey::store {

// Orders encoded memtable entries by their internal keys.
struct MemTableEntryOrder {
  int operator()(const char* a, const char* b) const;
};

// Recent writes, sorted by internal key, until they are flushed to a level-0 table. Each entry is
// one arena allocation: varint length, internal key, varint length, value. Add is for one thread
// at a time (the database's writer); Get and iterators may run concurrently with it. Owns its
// arena, so iterators must not outlive the table.
class MemTable {
  using Table = SkipList<const char*, MemTableEntryOrder>;

 public:
  struct Lookup {
    bool deleted = false;
    std::string value;
    friend bool operator==(const Lookup&, const Lookup&) = default;
  };

  MemTable() : table_(MemTableEntryOrder{}, &arena_) {}

  void Add(SequenceNumber sequence, ValueType type, std::string_view key, std::string_view value);
  // The newest version of `user_key` with a sequence at most `snapshot`, or nullopt if this table
  // has none.
  [[nodiscard]] std::optional<Lookup> Get(std::string_view user_key, SequenceNumber snapshot) const;
  [[nodiscard]] size_t ApproximateMemoryUsage() const { return arena_.MemoryUsage(); }
  [[nodiscard]] bool Empty() const;

  // Starts at the first entry.
  class Iterator {
   public:
    explicit Iterator(const MemTable* table) : it_(&table->table_) { it_.SeekToFirst(); }

    [[nodiscard]] bool Valid() const { return it_.Valid(); }
    void Next() { it_.Next(); }
    void Prev() { it_.Prev(); }
    void SeekToFirst() { it_.SeekToFirst(); }
    void SeekToLast() { it_.SeekToLast(); }
    // Moves to the first entry at or after `internal_key`.
    void Seek(std::string_view internal_key);
    [[nodiscard]] std::string_view InternalKey() const;
    [[nodiscard]] std::string_view Value() const;

   private:
    Table::Iterator it_;
    std::string seek_entry_;
  };

 private:
  Arena arena_;
  Table table_;
};

}  // namespace osprey::store

#endif  // OSPREY_STORE_MEMTABLE_H_
