from collections.abc import Iterable
from dataclasses import dataclass

from osprey.corpus.sentences import split_sentences
from osprey.corpus.structure import Section

# A passage closes before passing MAX_WORDS once it has at least CLOSE_AT_WORDS, so passages land
# near 100 words; see the chunking decision in the engineering notes of the corpus.
MAX_WORDS = 120
CLOSE_AT_WORDS = 80
LONG_SENTENCE_WORDS = 150
WINDOW_WORDS = 100
MIN_TAIL_WORDS = 20


@dataclass(frozen=True, slots=True)
class Chunk:
    section: str
    text: str
    words: int


def _units(paragraphs: Iterable[str]) -> list[list[str]]:
    """Sentences as word lists, with sentences over LONG_SENTENCE_WORDS cut into windows."""
    units: list[list[str]] = []
    for paragraph in paragraphs:
        for sentence in split_sentences(paragraph):
            words = sentence.split()
            if len(words) <= LONG_SENTENCE_WORDS:
                units.append(words)
                continue
            units.extend(words[i : i + WINDOW_WORDS] for i in range(0, len(words), WINDOW_WORDS))
    return units


def _chunk_section(section: Section) -> list[list[str]]:
    passages: list[list[str]] = []
    current: list[str] = []
    for unit in _units(section.paragraphs):
        if current and len(current) + len(unit) > MAX_WORDS and len(current) >= CLOSE_AT_WORDS:
            passages.append(current)
            current = []
        current = current + unit
    if current:
        if passages and len(current) < MIN_TAIL_WORDS:
            passages[-1] = passages[-1] + current
        else:
            passages.append(current)
    return passages


def chunk_sections(sections: Iterable[Section]) -> list[Chunk]:
    chunks: list[Chunk] = []
    for section in sections:
        for words in _chunk_section(section):
            chunks.append(Chunk(section=section.name, text=" ".join(words), words=len(words)))
    return chunks
