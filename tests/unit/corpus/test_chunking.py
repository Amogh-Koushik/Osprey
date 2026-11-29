from osprey.corpus.chunking import Chunk, chunk_sections
from osprey.corpus.structure import Section


def sentence(words: int, label: str = "w") -> str:
    # Capitalised so the sentence splitter sees a sentence start, as in real text.
    return " ".join([label.capitalize()] + [label] * (words - 2)) + " end."


def test_greedily_packs_sentences_up_to_one_hundred_and_twenty_words() -> None:
    section = Section(name="", paragraphs=(" ".join(sentence(30) for _ in range(8)),))
    chunks = chunk_sections([section])
    assert [chunk.words for chunk in chunks] == [120, 120]


def test_never_crosses_a_section_boundary() -> None:
    sections = [
        Section(name="", paragraphs=(sentence(60),)),
        Section(name="Life", paragraphs=(sentence(60),)),
    ]
    chunks = chunk_sections(sections)
    assert [(chunk.section, chunk.words) for chunk in chunks] == [("", 60), ("Life", 60)]


def test_merges_a_short_tail_into_the_previous_passage_of_its_section() -> None:
    # 110 + 15 passes 120, so the 15-word sentence starts a passage that is then merged back.
    section = Section(name="", paragraphs=(sentence(110) + " " + sentence(15),))
    chunks = chunk_sections([section])
    assert [chunk.words for chunk in chunks] == [125]


def test_keeps_a_short_section_that_has_only_one_passage() -> None:
    chunks = chunk_sections([Section(name="Death", paragraphs=("He died in 1900.",))])
    assert chunks == [Chunk(section="Death", text="He died in 1900.", words=4)]


def test_cuts_a_very_long_sentence_into_windows_of_one_hundred_words() -> None:
    chunks = chunk_sections([Section(name="", paragraphs=(sentence(250),))])
    assert [chunk.words for chunk in chunks] == [100, 100, 50]


def test_passage_text_preserves_every_word_in_order() -> None:
    paragraphs = tuple(" ".join(sentence(17, f"p{i}s{j}") for j in range(5)) for i in range(4))
    section = Section(name="", paragraphs=paragraphs)
    joined = " ".join(chunk.text for chunk in chunk_sections([section]))
    assert joined.split() == " ".join(paragraphs).split()
