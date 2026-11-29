import re
from dataclasses import dataclass

# Sections that hold references and navigation rather than content; matched case-insensitively.
_BOILERPLATE_SECTIONS = frozenset(
    {
        "references",
        "external links",
        "see also",
        "notes",
        "further reading",
        "sources",
        "bibliography",
        "citations",
        "footnotes",
        "explanatory notes",
        "works cited",
        "general and cited sources",
    }
)
_HEADING_MAX_WORDS = 10
_HEADING_MAX_CHARS = 80
_TABLE_PREFIXES = ("|", "!", "{|")
_BLOCK_SEPARATOR = re.compile(r"\n[ \t]*\n")
_REF_ELEMENT = re.compile(r"<ref[^>]*?/>|<ref[^>]*>.*?</ref>", re.S)
_TAG = re.compile(r"<[^<>]+>")
_INNERMOST_TEMPLATE = re.compile(r"\{\{[^{}]*\}\}")
_PIPED_LINK = re.compile(r"\[\[[^\[\]|]*\|([^\[\]]*)\]\]")
_PLAIN_LINK = re.compile(r"\[\[([^\[\]]*)\]\]")
_EMPTY_PARENTHESES = re.compile(r"\(\s*(?:[;,]\s*)*\)")
_SPACE_BEFORE_PUNCTUATION = re.compile(r"\s+([,.;:])")
_WHITESPACE = re.compile(r"\s+")


@dataclass(frozen=True, slots=True)
class Section:
    name: str
    paragraphs: tuple[str, ...]


@dataclass(frozen=True, slots=True)
class ParsedArticle:
    sections: tuple[Section, ...]
    removed_lists: int
    removed_table_lines: int
    removed_boilerplate_sections: int


def clean_inline(text: str) -> str:
    """Removes markup the source extraction left behind and normalizes spacing."""
    text = _REF_ELEMENT.sub(" ", text)
    text = _TAG.sub(" ", text)
    while True:
        # Templates nest, so remove innermost ones until none remain.
        reduced = _INNERMOST_TEMPLATE.sub(" ", text)
        if reduced == text:
            break
        text = reduced
    text = _PIPED_LINK.sub(r"\1", text)
    text = _PLAIN_LINK.sub(r"\1", text)
    text = _EMPTY_PARENTHESES.sub(" ", text)
    text = _WHITESPACE.sub(" ", text)
    return _SPACE_BEFORE_PUNCTUATION.sub(r"\1", text).strip()


def _is_heading(lines: list[str]) -> bool:
    if len(lines) != 1:
        return False
    line = lines[0]
    stripped = line.strip()
    return (
        not line[0].isspace()
        and not stripped.startswith(_TABLE_PREFIXES)
        and len(stripped) <= _HEADING_MAX_CHARS
        and len(stripped.split()) <= _HEADING_MAX_WORDS
        and stripped[-1] not in ".!?:;,"
    )


def _is_list(lines: list[str]) -> bool:
    indented = sum(1 for line in lines if line[0].isspace())
    return indented * 2 > len(lines)


class _ArticleBuilder:
    def __init__(self) -> None:
        self.sections: list[Section] = []
        self.name = ""
        self.paragraphs: list[str] = []
        self.skipping = False
        self.removed_lists = 0
        self.removed_table_lines = 0
        self.removed_boilerplate_sections = 0

    def start_section(self, name: str) -> None:
        self.flush()
        self.name = name
        self.skipping = name.lower() in _BOILERPLATE_SECTIONS
        if self.skipping:
            self.removed_boilerplate_sections += 1

    def add_block(self, lines: list[str]) -> None:
        if self.skipping:
            return
        kept = [line for line in lines if not line.strip().startswith(_TABLE_PREFIXES)]
        self.removed_table_lines += len(lines) - len(kept)
        if not kept:
            return
        if _is_list(kept):
            self.removed_lists += 1
            return
        paragraph = clean_inline(" ".join(line.strip() for line in kept))
        if paragraph:
            self.paragraphs.append(paragraph)

    def flush(self) -> None:
        if self.paragraphs:
            self.sections.append(Section(name=self.name, paragraphs=tuple(self.paragraphs)))
        self.paragraphs = []


def parse_article(text: str) -> ParsedArticle:
    """Splits extracted article text into sections of paragraphs, dropping lists and tables."""
    builder = _ArticleBuilder()
    for block in _BLOCK_SEPARATOR.split(text):
        lines = [line for line in block.split("\n") if line.strip()]
        if not lines:
            continue
        if _is_heading(lines):
            builder.start_section(lines[0].strip())
        else:
            builder.add_block(lines)
    builder.flush()
    return ParsedArticle(
        sections=tuple(builder.sections),
        removed_lists=builder.removed_lists,
        removed_table_lines=builder.removed_table_lines,
        removed_boilerplate_sections=builder.removed_boilerplate_sections,
    )
