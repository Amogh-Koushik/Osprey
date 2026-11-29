import pytest

from osprey.eval.answers import has_answer, normalize_answer


@pytest.mark.parametrize(
    ("raw", "normalized"),
    [
        ("The Beatles!", "beatles"),
        ("  14   December, 1972 ", "14 december 1972"),
        ("an apple a day", "apple day"),
        ("Rock 'n' Roll", "rock n roll"),
    ],
)
def test_normalizes_like_the_standard_squad_evaluation(raw: str, normalized: str) -> None:
    assert normalize_answer(raw) == normalized


def test_finds_an_answer_as_whole_words_in_a_passage() -> None:
    passage = "Apollo 17 left the Moon on 14 December 1972, the last crewed landing."
    assert has_answer(passage, ["December 1972"])
    assert has_answer(passage, ["nothing", "Apollo 17"])


def test_does_not_match_inside_a_longer_word_or_number() -> None:
    assert not has_answer("It happened in 19721.", ["1972"])
    assert not has_answer("A carpenter built it.", ["carpet"])


def test_an_answer_that_normalizes_to_nothing_never_matches() -> None:
    assert not has_answer("the end", ["The"])
