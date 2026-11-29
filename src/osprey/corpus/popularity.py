import gzip
import math
from collections import Counter
from collections.abc import Sequence
from pathlib import Path

import pyarrow as pa
import pyarrow.parquet as pq


def sum_clicks(months: Sequence[Path]) -> dict[str, int]:
    """Total clicks into each article over clickstream files of (referrer, target, type, count)."""
    clicks: Counter[str] = Counter()
    for month in months:
        with gzip.open(month, "rt", encoding="utf-8") as rows:
            for row in rows:
                _, target, _, count = row.rstrip("\n").split("\t")
                # Clickstream titles use underscores; article titles in the corpus use spaces.
                clicks[target.replace("_", " ")] += int(count)
    return dict(clicks)


def write_popularity(months: Sequence[Path], out: Path) -> int:
    """Writes title, clicks and log(1 + clicks), sorted by title; returns the number of titles."""
    clicks = sum_clicks(months)
    titles = sorted(clicks)
    table = pa.table(
        {
            "title": pa.array(titles, pa.string()),
            "clicks": pa.array([clicks[t] for t in titles], pa.uint64()),
            "log_popularity": pa.array([math.log1p(clicks[t]) for t in titles], pa.float64()),
        }
    )
    out.parent.mkdir(parents=True, exist_ok=True)
    temporary = out.with_name(out.name + ".tmp")
    pq.write_table(table, temporary, compression="zstd")
    temporary.replace(out)
    return len(titles)
