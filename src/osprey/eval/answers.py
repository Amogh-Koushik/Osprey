import re
import string
from collections.abc import Iterable

_ARTICLES = re.compile(r"\b(a|an|the)\b")
_PUNCTUATION = str.maketrans(dict.fromkeys(string.punctuation, " "))


def normalize_answer(text: str) -> str:
    """Lowercases, removes punctuation and the articles a, an and the, and collapses whitespace."""
    # The SQuAD evaluation deletes punctuation outright; replacing it with a space instead keeps
    # "rock 'n' roll" as three words, which the whole-word matching in has_answer relies on.
    text = text.lower().translate(_PUNCTUATION)
    return " ".join(_ARTICLES.sub(" ", text).split())


def has_answer(text: str, answers: Iterable[str]) -> bool:
    """Whether any normalized answer occurs in the normalized text as a run of whole words."""
    haystack = f" {normalize_answer(text)} "
    for answer in answers:
        needle = normalize_answer(answer)
        if needle and f" {needle} " in haystack:
            return True
    return False
