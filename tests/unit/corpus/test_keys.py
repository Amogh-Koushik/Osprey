import pytest

from osprey.corpus.keys import MAX_ORDINAL, MAX_PAGE_ID, KeyRangeError, passage_key


def test_passage_key_puts_the_page_id_above_a_sixteen_bit_ordinal() -> None:
    assert passage_key(1, 2) == 65538
    assert passage_key(12, 0) == 12 << 16


def test_passage_key_never_sets_the_top_bit_reserved_for_crawled_documents() -> None:
    assert passage_key(MAX_PAGE_ID, MAX_ORDINAL) < 2**63


@pytest.mark.parametrize(("page_id", "ordinal"), [(-1, 0), (2**32, 0), (0, -1), (0, 2**16)])
def test_passage_key_rejects_values_outside_their_fields(page_id: int, ordinal: int) -> None:
    with pytest.raises(KeyRangeError):
        passage_key(page_id, ordinal)
