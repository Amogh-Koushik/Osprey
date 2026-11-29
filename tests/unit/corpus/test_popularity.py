import gzip
import math
from pathlib import Path

import pyarrow.parquet as pq

from osprey.corpus.popularity import sum_clicks, write_popularity


def _month(path: Path, rows: list[tuple[str, str, str, int]]) -> Path:
    with gzip.open(path, "wt", encoding="utf-8") as out:
        for prev, curr, kind, count in rows:
            out.write(f"{prev}\t{curr}\t{kind}\t{count}\n")
    return path


def test_sums_every_incoming_click_per_target_over_all_months(tmp_path: Path) -> None:
    first = _month(
        tmp_path / "a.tsv.gz",
        [("other-search", "Red_kite", "external", 50), ("Bird", "Red_kite", "link", 20)],
    )
    second = _month(
        tmp_path / "b.tsv.gz",
        [("other-empty", "Red_kite", "external", 5), ("Bird", "Osprey", "link", 12)],
    )
    assert sum_clicks([first, second]) == {"Red kite": 75, "Osprey": 12}


def test_writes_titles_with_clicks_and_log_popularity_sorted_by_title(tmp_path: Path) -> None:
    month = _month(tmp_path / "a.tsv.gz", [("x", "Osprey", "link", 12), ("x", "Bird", "link", 99)])
    out = tmp_path / "popularity.parquet"
    write_popularity([month], out)
    table = pq.read_table(out)
    assert table.column("title").to_pylist() == ["Bird", "Osprey"]
    assert table.column("clicks").to_pylist() == [99, 12]
    assert table.column("log_popularity").to_pylist() == [math.log1p(99), math.log1p(12)]
