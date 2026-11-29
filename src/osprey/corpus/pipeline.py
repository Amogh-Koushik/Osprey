import json
import random
from collections import Counter
from collections.abc import Iterator, Mapping, Sequence
from dataclasses import asdict, dataclass, field, fields
from pathlib import Path
from typing import Any

import pyarrow as pa
import pyarrow.parquet as pq

from osprey.corpus.chunking import chunk_sections
from osprey.corpus.filters import is_disambiguation
from osprey.corpus.keys import MAX_ORDINAL, KeyRangeError, passage_key
from osprey.corpus.structure import parse_article

# Raised whenever the output format or the passage rules change, so old corpora are recognisable.
PIPELINE_VERSION = 1
MIN_ARTICLE_WORDS = 50
PASSAGES_PER_PART = 200_000
ROW_GROUP_ROWS = 20_000
HISTOGRAM_BIN_WORDS = 10

_PASSAGE_FIELDS: list[pa.Field[Any]] = [
    pa.field("page_id", pa.uint32()),
    pa.field("ordinal", pa.uint16()),
    pa.field("title", pa.string()),
    pa.field("section", pa.string()),
    pa.field("text", pa.string()),
    pa.field("passage_words", pa.uint16()),
    pa.field("article_words", pa.uint32()),
]
PASSAGE_SCHEMA = pa.schema(_PASSAGE_FIELDS)


class SourceDataError(ValueError):
    """Raised when a source file has a missing value where every article needs one."""


def _strings(table: pa.Table, name: str, source: Path) -> list[str]:
    values = table.column(name).to_pylist()
    if any(value is None for value in values):
        raise SourceDataError(f"{source}: column {name} has missing values")
    return [str(value) for value in values]


@dataclass(slots=True)
class CorpusStats:
    articles_read: int = 0
    dropped_empty: int = 0
    dropped_disambiguation: int = 0
    dropped_short: int = 0
    articles_kept: int = 0
    passages: int = 0
    words: int = 0
    sections: int = 0
    removed_lists: int = 0
    removed_table_lines: int = 0
    removed_boilerplate_sections: int = 0
    passage_words_histogram: dict[str, int] = field(default_factory=dict)
    article_words_histogram: dict[str, int] = field(default_factory=dict)

    def merge(self, other: CorpusStats) -> None:
        for item in fields(self):
            mine, theirs = getattr(self, item.name), getattr(other, item.name)
            if isinstance(mine, dict):
                merged = Counter(mine)
                merged.update(theirs)
                setattr(self, item.name, dict(sorted(merged.items(), key=lambda kv: int(kv[0]))))
            else:
                setattr(self, item.name, mine + theirs)


def _bucket(words: int, width: int) -> str:
    return str(words // width * width)


def _bump(histogram: dict[str, int], key: str) -> None:
    histogram[key] = histogram.get(key, 0) + 1


def select_rows(row_counts: Sequence[int], count: int | None, seed: int) -> list[list[int]]:
    """Row indices to read from each source file: all rows, or `count` drawn uniformly from all."""
    if count is None:
        return [list(range(n)) for n in row_counts]
    total = sum(row_counts)
    # Sampling, not security: a seeded generator makes the tier reproducible.
    chosen = sorted(random.Random(seed).sample(range(total), min(count, total)))  # noqa: S311
    per_file: list[list[int]] = [[] for _ in row_counts]
    file_index, file_start = 0, 0
    for row in chosen:
        while row >= file_start + row_counts[file_index]:
            file_start += row_counts[file_index]
            file_index += 1
        per_file[file_index].append(row - file_start)
    return per_file


def _passage_rows(
    page_id: int, title: str, text: str, stats: CorpusStats
) -> list[dict[str, object]]:
    stats.articles_read += 1
    if not text.strip():
        stats.dropped_empty += 1
        return []
    if is_disambiguation(title, text):
        stats.dropped_disambiguation += 1
        return []
    parsed = parse_article(text)
    stats.removed_lists += parsed.removed_lists
    stats.removed_table_lines += parsed.removed_table_lines
    stats.removed_boilerplate_sections += parsed.removed_boilerplate_sections
    chunks = chunk_sections(parsed.sections)
    article_words = sum(chunk.words for chunk in chunks)
    if article_words < MIN_ARTICLE_WORDS:
        stats.dropped_short += 1
        return []
    if len(chunks) > MAX_ORDINAL + 1:
        raise KeyRangeError(f"page {page_id} ({title}) has {len(chunks)} passages, over 65,536")
    stats.articles_kept += 1
    stats.sections += len(parsed.sections)
    stats.passages += len(chunks)
    stats.words += article_words
    _bump(stats.article_words_histogram, _bucket(article_words, 100))
    rows: list[dict[str, object]] = []
    for ordinal, chunk in enumerate(chunks):
        passage_key(page_id, ordinal)
        _bump(stats.passage_words_histogram, _bucket(chunk.words, HISTOGRAM_BIN_WORDS))
        rows.append(
            {
                "page_id": page_id,
                "ordinal": ordinal,
                "title": title,
                "section": chunk.section,
                "text": chunk.text,
                "passage_words": chunk.words,
                "article_words": article_words,
            }
        )
    return rows


def _write_atomically(table: pa.Table, path: Path, metadata: Mapping[str, str]) -> None:
    table = table.replace_schema_metadata(dict(metadata))
    temporary = path.with_name(path.name + ".tmp")
    pq.write_table(table, temporary, compression="zstd", row_group_size=ROW_GROUP_ROWS)
    temporary.replace(path)


def _stage_source(
    source: Path, rows: list[int], staged: Path, metadata: Mapping[str, str]
) -> CorpusStats:
    stats_path = staged.with_suffix(".stats.json")
    if staged.exists() and stats_path.exists():
        return CorpusStats(**json.loads(stats_path.read_text()))
    stats = CorpusStats()
    table = pq.read_table(source, columns=["id", "title", "text"]).take(rows)
    passages: list[dict[str, object]] = []
    ids = _strings(table, "id", source)
    titles = _strings(table, "title", source)
    texts = _strings(table, "text", source)
    for page_id, title, text in zip(ids, titles, texts, strict=True):
        passages.extend(_passage_rows(int(page_id), title, text, stats))
    passages.sort(key=lambda row: (row["page_id"], row["ordinal"]))
    _write_atomically(pa.Table.from_pylist(passages, schema=PASSAGE_SCHEMA), staged, metadata)
    temporary = stats_path.with_name(stats_path.name + ".tmp")
    temporary.write_text(json.dumps(asdict(stats)))
    temporary.replace(stats_path)
    return stats


def _iter_parts(staged_files: Sequence[Path]) -> Iterator[pa.Table]:
    tables = [pq.read_table(path) for path in staged_files]
    merged = pa.concat_tables(tables).sort_by([("page_id", "ascending"), ("ordinal", "ascending")])
    for start in range(0, merged.num_rows, PASSAGES_PER_PART):
        yield merged.slice(start, PASSAGES_PER_PART)


def build_corpus(
    sources: Sequence[Path],
    out_dir: Path,
    articles: int | None,
    seed: int,
    description: Mapping[str, str],
) -> CorpusStats:
    """Builds passages from Hub-schema Parquet `sources` into `out_dir`; resumes finished steps."""
    stats_path = out_dir / "stats.json"
    if stats_path.exists():
        finished = json.loads(stats_path.read_text())
        finished.pop("metadata")
        return CorpusStats(**finished)
    staging = out_dir / "staging"
    staging.mkdir(parents=True, exist_ok=True)
    metadata = {
        "osprey.pipeline_version": str(PIPELINE_VERSION),
        "osprey.section_levels": "1",
        **{f"osprey.{key}": value for key, value in description.items()},
    }
    row_counts = [pq.ParquetFile(source).metadata.num_rows for source in sources]
    selections = select_rows(row_counts, articles, seed)
    total = CorpusStats()
    staged_files = []
    for index, (source, rows) in enumerate(zip(sources, selections, strict=True)):
        staged = staging / f"{index:05d}-{source.stem}.parquet"
        total.merge(_stage_source(source, rows, staged, metadata))
        staged_files.append(staged)
    for old_part in out_dir.glob("part-*.parquet"):
        old_part.unlink()
    for number, part in enumerate(_iter_parts(staged_files)):
        _write_atomically(part, out_dir / f"part-{number:05d}.parquet", metadata)
    temporary = stats_path.with_name("stats.json.tmp")
    temporary.write_text(json.dumps({**asdict(total), "metadata": metadata}, indent=2))
    temporary.replace(stats_path)
    return total
