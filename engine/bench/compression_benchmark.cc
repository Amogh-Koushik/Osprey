#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "absl/log/check.h"
#include "benchmark/benchmark.h"
#include "lz4.h"
#include "osprey/store/block_builder.h"
#include "zstd.h"

namespace {

// Passage-like text: a Zipf-weighted vocabulary, sentences, occasional numbers. Real Wikipedia
// passages compress differently; this approximates them until the benchmark runs on Tier S data.
std::string SyntheticPassage(std::mt19937_64& random) {
  static const std::vector<std::string_view> kWords = {
      "the",     "of",         "and",      "in",         "to",       "was",        "a",
      "is",      "for",        "on",       "as",         "by",       "with",       "he",
      "that",    "at",         "from",     "his",        "it",       "an",         "were",
      "are",     "which",      "this",     "also",       "be",       "has",        "or",
      "had",     "first",      "one",      "their",      "its",      "new",        "after",
      "who",     "they",       "two",      "her",        "she",      "city",       "school",
      "river",   "university", "national", "album",      "film",     "season",     "team",
      "war",     "history",    "county",   "village",    "church",   "station",    "species",
      "village", "railway",    "football", "population", "district", "government", "music",
      "party"};
  std::vector<double> weights;
  for (size_t rank = 1; rank <= kWords.size(); ++rank) {
    weights.push_back(1.0 / static_cast<double>(rank));
  }
  std::discrete_distribution<size_t> pick(weights.begin(), weights.end());
  std::string text;
  for (int word = 0; word < 100; ++word) {
    if (random() % 15 == 0) {
      text += std::to_string(1800 + (random() % 225));
    } else {
      text += kWords[pick(random)];
    }
    text += (word % 17 == 16) ? ". " : " ";
  }
  return text;
}

// 4 KiB blocks in our block format, with passage keys like the docstore's "p" keys.
std::vector<std::string> Blocks() {
  std::mt19937_64 random(7);
  std::vector<std::string> blocks;
  osprey::store::BlockBuilder builder(16);
  uint64_t page = 12;
  for (int passage = 0; passage < 4000; ++passage) {
    page += 1 + (random() % 40);
    builder.Add("p" + std::to_string(page) + "/" + std::to_string(passage % 7),
                SyntheticPassage(random));
    if (builder.CurrentSizeEstimate() >= 4096) {
      blocks.emplace_back(builder.Finish());
      builder.Reset();
    }
  }
  return blocks;
}

const std::vector<std::string>& SharedBlocks() {
  static const std::vector<std::string> blocks = Blocks();
  return blocks;
}

template <typename Compress>
void RecordRatio(benchmark::State& state, Compress compress) {
  size_t raw = 0;
  size_t packed = 0;
  for (const std::string& block : SharedBlocks()) {
    raw += block.size();
    packed += compress(block).size();
  }
  state.counters["ratio"] = static_cast<double>(raw) / static_cast<double>(packed);
}

std::string Lz4Compress(std::string_view block) {
  std::string out(LZ4_compressBound(static_cast<int>(block.size())), '\0');
  const int size = LZ4_compress_default(block.data(), out.data(), static_cast<int>(block.size()),
                                        static_cast<int>(out.size()));
  CHECK_GT(size, 0);
  out.resize(size);
  return out;
}

std::string ZstdCompress(std::string_view block, int level) {
  std::string out(ZSTD_compressBound(block.size()), '\0');
  const size_t size = ZSTD_compress(out.data(), out.size(), block.data(), block.size(), level);
  CHECK(!ZSTD_isError(size));
  out.resize(size);
  return out;
}

void BM_Lz4Compress(benchmark::State& state) {
  size_t bytes = 0;
  for (auto _ : state) {
    for (const std::string& block : SharedBlocks()) {
      benchmark::DoNotOptimize(Lz4Compress(block));
      bytes += block.size();
    }
  }
  state.SetBytesProcessed(static_cast<int64_t>(bytes));
  RecordRatio(state, Lz4Compress);
}
BENCHMARK(BM_Lz4Compress);

void BM_Lz4Decompress(benchmark::State& state) {
  std::vector<std::string> packed;
  for (const std::string& block : SharedBlocks()) {
    packed.push_back(Lz4Compress(block));
  }
  std::string out(8192, '\0');
  size_t bytes = 0;
  for (auto _ : state) {
    for (size_t i = 0; i < packed.size(); ++i) {
      int size =
          LZ4_decompress_safe(packed[i].data(), out.data(), static_cast<int>(packed[i].size()),
                              static_cast<int>(out.size()));
      benchmark::DoNotOptimize(size);
      bytes += SharedBlocks()[i].size();
    }
  }
  state.SetBytesProcessed(static_cast<int64_t>(bytes));
}
BENCHMARK(BM_Lz4Decompress);

void BM_ZstdCompress(benchmark::State& state) {
  const int level = static_cast<int>(state.range(0));
  size_t bytes = 0;
  for (auto _ : state) {
    for (const std::string& block : SharedBlocks()) {
      benchmark::DoNotOptimize(ZstdCompress(block, level));
      bytes += block.size();
    }
  }
  state.SetBytesProcessed(static_cast<int64_t>(bytes));
  RecordRatio(state, [level](std::string_view block) { return ZstdCompress(block, level); });
}
BENCHMARK(BM_ZstdCompress)->Arg(1)->Arg(3);

void BM_ZstdDecompress(benchmark::State& state) {
  const int level = static_cast<int>(state.range(0));
  std::vector<std::string> packed;
  for (const std::string& block : SharedBlocks()) {
    packed.push_back(ZstdCompress(block, level));
  }
  std::string out(8192, '\0');
  size_t bytes = 0;
  for (auto _ : state) {
    for (size_t i = 0; i < packed.size(); ++i) {
      size_t size = ZSTD_decompress(out.data(), out.size(), packed[i].data(), packed[i].size());
      benchmark::DoNotOptimize(size);
      bytes += SharedBlocks()[i].size();
    }
  }
  state.SetBytesProcessed(static_cast<int64_t>(bytes));
}
BENCHMARK(BM_ZstdDecompress)->Arg(1)->Arg(3);

}  // namespace
