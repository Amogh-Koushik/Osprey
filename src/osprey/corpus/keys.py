MAX_PAGE_ID = 2**32 - 1
MAX_ORDINAL = 2**16 - 1


class KeyRangeError(ValueError):
    """Raised when a page id or ordinal does not fit its field of the passage key."""


def passage_key(page_id: int, ordinal: int) -> int:
    # The ordinal takes the low 16 bits and the page id the next 32; bit 63 stays clear because
    # crawled documents set it (DESIGN.md section 5.2).
    if not 0 <= page_id <= MAX_PAGE_ID:
        raise KeyRangeError(f"page id {page_id} does not fit in 32 bits")
    if not 0 <= ordinal <= MAX_ORDINAL:
        raise KeyRangeError(f"ordinal {ordinal} of page {page_id} does not fit in 16 bits")
    return page_id << 16 | ordinal
