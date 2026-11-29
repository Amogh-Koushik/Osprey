import json
from pathlib import Path
from typing import Any

import pyarrow as pa
import pyarrow.parquet as pq

from osprey.corpus.keys import passage_key
from osprey.corpus.pipeline import CorpusStats, build_corpus, select_rows
from osprey.corpus.synthetic import write_synthetic_source


def test_select_rows_draws_the_same_sample_for_the_same_seed() -> None:
    first = select_rows([100, 50, 80], count=30, seed=7)
    assert first == select_rows([100, 50, 80], count=30, seed=7)
    assert sum(len(rows) for rows in first) == 30
    assert all(rows == sorted(set(rows)) for rows in first)
    assert all(
        0 <= row < limit for rows, limit in zip(first, [100, 50, 80], strict=True) for row in rows
    )


def test_select_rows_takes_everything_without_a_count() -> None:
    assert select_rows([3, 2], count=None, seed=1) == [[0, 1, 2], [0, 1]]


def _column(table: pa.Table, name: str) -> list[Any]:
    values: list[Any] = table.column(name).to_pylist()
    return values


def _build(tmp_path: Path) -> tuple[Path, CorpusStats]:
    sources = [
        write_synthetic_source(
            tmp_path / "raw" / f"s{i}.parquet", articles=60, seed=i, first_page_id=1 + 1000 * i
        )
        for i in range(2)
    ]
    out_dir = tmp_path / "corpus"
    return out_dir, build_corpus(
        sources, out_dir, articles=None, seed=3, description={"source": "synthetic"}
    )


def test_build_writes_passages_sorted_by_key_with_valid_fields(tmp_path: Path) -> None:
    out_dir, stats = _build(tmp_path)
    table = pq.read_table(sorted(out_dir.glob("part-*.parquet")))
    page_ids = _column(table, "page_id")
    ordinals = _column(table, "ordinal")
    keys = [passage_key(p, o) for p, o in zip(page_ids, ordinals, strict=True)]
    assert keys == sorted(keys)
    assert len(set(keys)) == len(keys)
    assert table.num_rows == stats.passages
    words = _column(table, "passage_words")
    texts = _column(table, "text")
    assert all(w == len(t.split()) for w, t in zip(words, texts, strict=True))
    assert str(table.schema.field("page_id").type) == "uint32"
    assert str(table.schema.field("ordinal").type) == "uint16"


def test_ordinals_count_up_from_zero_within_each_article(tmp_path: Path) -> None:
    out_dir, _ = _build(tmp_path)
    table = pq.read_table(sorted(out_dir.glob("part-*.parquet")), columns=["page_id", "ordinal"])
    expected: dict[int, int] = {}
    for page_id, ordinal in zip(_column(table, "page_id"), _column(table, "ordinal"), strict=True):
        assert ordinal == expected.get(page_id, 0)
        expected[page_id] = ordinal + 1


def test_filters_are_applied_and_counted(tmp_path: Path) -> None:
    out_dir, stats = _build(tmp_path)
    assert stats.articles_read == 120
    assert stats.dropped_disambiguation > 0
    assert stats.dropped_short > 0
    assert (
        stats.articles_kept
        == stats.articles_read
        - stats.dropped_empty
        - stats.dropped_disambiguation
        - stats.dropped_short
    )
    titles = set(
        _column(pq.read_table(sorted(out_dir.glob("part-*.parquet")), columns=["title"]), "title")
    )
    assert not any(t.endswith("(disambiguation)") for t in titles)
    assert len(titles) == stats.articles_kept


def test_statistics_are_written_next_to_the_parts(tmp_path: Path) -> None:
    out_dir, stats = _build(tmp_path)
    written = json.loads((out_dir / "stats.json").read_text())
    assert written["passages"] == stats.passages
    assert sum(written["passage_words_histogram"].values()) == stats.passages


def test_a_second_build_reuses_the_finished_corpus(tmp_path: Path) -> None:
    out_dir, first = _build(tmp_path)
    before = {p.name: p.stat().st_mtime_ns for p in out_dir.glob("part-*.parquet")}
    _, second = _build(tmp_path)
    after = {p.name: p.stat().st_mtime_ns for p in out_dir.glob("part-*.parquet")}
    assert before == after
    assert second == first


def test_an_interrupted_build_resumes_from_finished_source_files(tmp_path: Path) -> None:
    out_dir, first = _build(tmp_path)
    for path in [*out_dir.glob("part-*.parquet"), out_dir / "stats.json"]:
        path.unlink()
    staged = sorted((out_dir / "staging").glob("*.parquet"))
    staged_times = [p.stat().st_mtime_ns for p in staged]
    staged[-1].unlink()
    _, resumed = _build(tmp_path)
    assert resumed == first
    assert [p.stat().st_mtime_ns for p in staged[:-1]] == staged_times[:-1]
