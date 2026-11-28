#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "benchmark/benchmark.h"
#include "osprey/text/analyzer.h"

namespace {

// Word frequencies in English follow a power law, so a Zipf-like draw from a fixed vocabulary
// gives a token mix closer to real text than uniform sampling. One word in twenty is accented to
// exercise the non-ASCII path, about what an English encyclopedia contains in names.
std::string SyntheticText(size_t target_bytes, uint64_t seed) {
  const std::vector<std::string_view> vocabulary = {
      "the",        "of",     "and",       "in",      "to",      "was",    "a",        "is",
      "for",        "on",     "as",        "by",      "with",    "he",     "that",     "at",
      "from",       "his",    "it",        "an",      "were",    "are",    "which",    "this",
      "also",       "be",     "has",       "or",      "had",     "first",  "one",      "their",
      "its",        "new",    "after",     "who",     "they",    "two",    "her",      "she",
      "been",       "other",  "when",      "time",    "during",  "there",  "into",     "school",
      "more",       "may",    "years",     "over",    "only",    "year",   "most",     "would",
      "world",      "city",   "some",      "where",   "between", "later",  "three",    "state",
      "such",       "then",   "national",  "used",    "made",    "known",  "under",    "many",
      "university", "united", "while",     "part",    "season",  "team",   "these",    "american",
      "than",       "film",   "second",    "born",    "south",   "became", "states",   "war",
      "through",    "being",  "including", "both",    "before",  "north",  "high",     "however",
      "people",     "family", "early",     "history", "album",   "area",   "released", "work",
      "government"};
  const std::vector<std::string_view> accented = {"café", "Zürich", "São", "Dvořák", "Ångström"};
  std::mt19937_64 random(seed);
  std::vector<double> weights;
  for (size_t rank = 1; rank <= vocabulary.size(); ++rank) {
    weights.push_back(1.0 / static_cast<double>(rank));
  }
  std::discrete_distribution<size_t> pick_word(weights.begin(), weights.end());
  std::string text;
  while (text.size() < target_bytes) {
    text +=
        (random() % 20 == 0) ? accented[random() % accented.size()] : vocabulary[pick_word(random)];
    text += (random() % 12 == 0) ? ", " : " ";
  }
  return text;
}

void BM_AnalyzePassage(benchmark::State& state) {
  absl::StatusOr<osprey::text::Analyzer> analyzer = osprey::text::Analyzer::Create();
  CHECK(analyzer.ok()) << analyzer.status();
  // About 100 words, the passage size of the corpus pipeline.
  const std::string text = SyntheticText(600, 42);
  size_t tokens = 0;
  for (auto _ : state) {
    const std::vector<osprey::text::Token> result = analyzer->Analyze(text);
    tokens += result.size();
    benchmark::DoNotOptimize(result.data());
  }
  state.SetBytesProcessed(static_cast<int64_t>(state.iterations() * text.size()));
  state.counters["tokens/s"] =
      benchmark::Counter(static_cast<double>(tokens), benchmark::Counter::kIsRate);
}
BENCHMARK(BM_AnalyzePassage);

}  // namespace
