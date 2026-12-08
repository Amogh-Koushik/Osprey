#include <map>
#include <string>

#include "store.h"

namespace osprey::bench {

std::map<std::string, StoreFactory> Engines() {
  return {{"osprey", OpenOsprey}, {"leveldb", OpenLevelDb}};
}

}  // namespace osprey::bench
