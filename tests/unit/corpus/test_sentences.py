from osprey.corpus.sentences import split_sentences


def test_splits_after_terminal_punctuation_before_a_capital() -> None:
    assert split_sentences("Ravens are clever. They solve puzzles! Do crows too? Yes.") == [
        "Ravens are clever.",
        "They solve puzzles!",
        "Do crows too?",
        "Yes.",
    ]


def test_does_not_split_after_abbreviations() -> None:
    assert split_sentences("Dr. Smith met Mr. Jones, e.g. at noon. They talked.") == [
        "Dr. Smith met Mr. Jones, e.g. at noon.",
        "They talked.",
    ]


def test_does_not_split_after_single_initials() -> None:
    assert split_sentences("J. R. R. Tolkien wrote it. It sold well.") == [
        "J. R. R. Tolkien wrote it.",
        "It sold well.",
    ]


def test_does_not_split_decimals_or_before_lowercase() -> None:
    assert split_sentences("Pi is 3.14 roughly. the end") == ["Pi is 3.14 roughly. the end"]


def test_keeps_closing_quotes_with_their_sentence() -> None:
    assert split_sentences('He said "Stop." Then he left.') == ['He said "Stop."', "Then he left."]


def test_empty_text_has_no_sentences() -> None:
    assert split_sentences("   ") == []
