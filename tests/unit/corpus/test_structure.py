from osprey.corpus.structure import Section, clean_inline, parse_article

ARTICLE = (
    "Anarchism is a political philosophy.\n\n"
    "It has a long history.\n\n"
    "History \n\n"
    "Pre-modern era \n\n"
    "Before towns existed, people lived without states.\n\n"
    "Notable people:\n Emma Goldman\n Peter Kropotkin\n\n"
    '{| class="wikitable"\n|-\n!Year\n|1900\n|}\n\n'
    "See also\n\n List of anarchists\n\n"
    "References\n\nSome citation text here.\n"
)


def test_parses_lead_and_headed_sections() -> None:
    parsed = parse_article(ARTICLE)
    assert parsed.sections == (
        Section(
            name="", paragraphs=("Anarchism is a political philosophy.", "It has a long history.")
        ),
        Section(
            name="Pre-modern era",
            paragraphs=("Before towns existed, people lived without states.",),
        ),
    )


def test_counts_what_it_removes() -> None:
    parsed = parse_article(ARTICLE)
    assert parsed.removed_lists == 1
    assert parsed.removed_table_lines == 5
    assert parsed.removed_boilerplate_sections == 2


def test_a_punctuated_or_long_single_line_block_is_text_not_a_heading() -> None:
    parsed = parse_article("Lead text.\n\nThis line ends with a period.\n\nShort")
    assert parsed.sections == (
        Section(name="", paragraphs=("Lead text.", "This line ends with a period.")),
    )


def test_joins_the_lines_of_a_paragraph_block() -> None:
    parsed = parse_article("First line\ncontinues here.")
    assert parsed.sections == (Section(name="", paragraphs=("First line continues here.",)),)


def test_clean_inline_removes_markup_and_empty_parentheses() -> None:
    assert clean_inline("Adelaide ( ;  ) is a {{lang|en|city}} in [[Australia]]<ref>x</ref> .") == (
        "Adelaide is a in Australia."
    )
    assert (
        clean_inline("See [[Paris|the capital]] and {{a|{{b}}}} now") == "See the capital and now"
    )
    assert clean_inline("a <br/> b   c") == "a b c"
