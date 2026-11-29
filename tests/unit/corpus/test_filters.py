import pytest

from osprey.corpus.filters import is_disambiguation


@pytest.mark.parametrize(
    ("title", "text"),
    [
        ("Mercury (disambiguation)", "Mercury is the closest planet to the Sun."),
        ("Ada", "Ada may refer to:\n\n Ada Lovelace"),
        ("AM", "AM or Am may refer to: \n\n Amplitude modulation"),
        ("Bass", "Bass is a low pitch.\nBass may also refer to:\n Bass guitar"),
        ("Kite", "Kite can refer to:\n Kite (bird)"),
    ],
)
def test_recognises_disambiguation_pages(title: str, text: str) -> None:
    assert is_disambiguation(title, text)


@pytest.mark.parametrize(
    ("title", "text"),
    [
        (
            "Abatement",
            "Abatement refers generally to a lessening; specifically, it may refer to a tax.",
        ),
        ("Kite", "A kite is a tethered aircraft.\nThe word may refer to: rare uses in heraldry."),
    ],
)
def test_keeps_articles_that_only_mention_referring(title: str, text: str) -> None:
    assert not is_disambiguation(title, text)
