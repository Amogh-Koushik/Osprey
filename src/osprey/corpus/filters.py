import re

# A disambiguation page introduces its list of meanings with a line ending in "refer to:".
_REFER_TO_LINE = re.compile(r"\brefers? to:\s*$", re.IGNORECASE)
_LINES_TO_CHECK = 3


def is_disambiguation(title: str, text: str) -> bool:
    if title.endswith("(disambiguation)"):
        return True
    lines = [line for line in text.split("\n") if line.strip()][:_LINES_TO_CHECK]
    return any(_REFER_TO_LINE.search(line) for line in lines)
