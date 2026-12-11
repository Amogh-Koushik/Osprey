#ifndef OSPREY_TESTS_INDEX_TEST_CORPUS_H_
#define OSPREY_TESTS_INDEX_TEST_CORPUS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace osprey::index::testing_corpus {

struct Passage {
  uint64_t global_key = 0;
  std::string title;
  std::string section;
  std::string text;
};

// A deterministic synthetic corpus: articles of consecutive passages, words from a Zipf
// vocabulary of made-up words (so stemming leaves most of them alone), some English stopwords,
// and article topic words repeated across an article's passages.
// Made-up words built from syllables; index i is the word's Zipf rank.
inline std::vector<std::string> SyntheticWords(size_t vocabulary) {
  static constexpr std::array<std::string_view, 12> kSyllables = {
      "ka", "lo", "mi", "ne", "ru", "sa", "to", "vi", "ze", "qu", "do", "fy"};
  std::vector<std::string> words;
  for (size_t i = 0; i < vocabulary; ++i) {
    std::string word;
    // Digits of i in base 12, least significant first; i = 0 still gets one syllable.
    for (size_t n = i; word.empty() || n > 0; n /= kSyllables.size()) {
      word += kSyllables[n % kSyllables.size()];
    }
    words.push_back(word + "x");
  }
  return words;
}

// One word of passage text: a stopword one time in ten, the article's topic one time in ten,
// otherwise a Zipf-distributed vocabulary word.
inline std::string PassageWord(std::mt19937_64& random, const std::vector<std::string>& words,
                               std::discrete_distribution<size_t>& pick, const std::string& topic) {
  static constexpr std::array<std::string_view, 6> kStopwords = {"the", "of", "and",
                                                                 "in",  "a",  "is"};
  const uint64_t draw = random() % 10;
  if (draw == 0) {
    return std::string(kStopwords[random() % kStopwords.size()]);
  }
  return draw == 1 ? topic : words[pick(random)];
}

inline std::vector<Passage> SyntheticPassages(size_t passages, uint64_t seed,
                                              size_t vocabulary = 2000) {
  std::mt19937_64 random(seed);
  const std::vector<std::string> words = SyntheticWords(vocabulary);
  std::vector<double> weights(vocabulary);
  for (size_t i = 0; i < vocabulary; ++i) {
    weights[i] = 1.0 / static_cast<double>(i + 1);
  }
  std::discrete_distribution<size_t> pick(weights.begin(), weights.end());
  std::vector<Passage> result;
  uint32_t page = 10;
  while (result.size() < passages) {
    page += 1 + static_cast<uint32_t>(random() % 7);
    const std::string& topic = words[50 + (random() % (vocabulary - 50))];
    const std::string title = topic + " " + words[pick(random)];
    const size_t article_passages = 1 + (random() % 6);
    for (size_t ordinal = 0; ordinal < article_passages && result.size() < passages; ++ordinal) {
      Passage passage{.global_key = (uint64_t{page} << 16) | ordinal,
                      .title = title,
                      .section = ordinal == 0 ? "" : "History",
                      .text = {}};
      const size_t length = random() % 20 == 0 ? 200 + (random() % 300) : 20 + (random() % 120);
      for (size_t word = 0; word < length; ++word) {
        passage.text += PassageWord(random, words, pick, topic);
        passage.text += word % 15 == 14 ? ". " : " ";
      }
      result.push_back(std::move(passage));
    }
  }
  return result;
}

}  // namespace osprey::index::testing_corpus

#endif  // OSPREY_TESTS_INDEX_TEST_CORPUS_H_
