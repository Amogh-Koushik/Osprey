import random
from pathlib import Path

import pyarrow as pa
import pyarrow.parquet as pq

_WORDS = [
    "river",
    "city",
    "music",
    "school",
    "history",
    "war",
    "album",
    "film",
    "team",
    "season",
    "state",
    "century",
    "village",
    "family",
    "station",
    "county",
    "language",
    "island",
    "church",
    "university",
    "party",
    "bridge",
    "mountain",
    "road",
    "species",
    "novel",
    "science",
    "museum",
    "railway",
    "battle",
    "empire",
    "king",
    "garden",
    "market",
    "painter",
    "poet",
    "harbour",
    "festival",
]


def _sentence(rng: random.Random) -> str:
    words = [rng.choice(_WORDS) for _ in range(rng.randint(6, 24))]
    return words[0].capitalize() + " " + " ".join(words[1:]) + "."


def _paragraph(rng: random.Random) -> str:
    return " ".join(_sentence(rng) for _ in range(rng.randint(2, 7)))


def _article_text(rng: random.Random) -> str:
    blocks = [_paragraph(rng) for _ in range(rng.randint(1, 3))]
    for _ in range(rng.randint(0, 4)):
        blocks.append(rng.choice(_WORDS).capitalize() + " ")
        blocks.extend(_paragraph(rng) for _ in range(rng.randint(1, 3)))
        if rng.random() < 0.2:
            blocks.append("Members:\n " + "\n ".join(rng.sample(_WORDS, 3)))
        if rng.random() < 0.1:
            blocks.append('{| class="wikitable"\n|-\n!Year\n|1900\n|}')
    blocks.extend(["References", "Citation text that is never indexed."])
    return "\n\n".join(blocks)


def write_synthetic_source(path: Path, articles: int, seed: int, first_page_id: int) -> Path:
    """Writes Wikipedia-shaped articles (the Hub schema) from a seed, for tests and Tier CI."""
    # Test data, not security: a seeded generator makes the corpus reproducible.
    rng = random.Random(seed)  # noqa: S311
    ids, titles, texts = [], [], []
    for i in range(articles):
        page_id = first_page_id + i
        kind = rng.random()
        title = f"{rng.choice(_WORDS).capitalize()} {page_id}"
        if kind < 0.05:
            text = f"{title} may refer to:\n\n {rng.choice(_WORDS)}\n {rng.choice(_WORDS)}"
        elif kind < 0.10:
            text = _sentence(rng)
        else:
            text = _article_text(rng)
        ids.append(str(page_id))
        titles.append(title)
        texts.append(text)
    table = pa.table(
        {
            "id": ids,
            "url": [f"https://en.wikipedia.org/wiki?curid={i}" for i in ids],
            "title": titles,
            "text": texts,
        }
    )
    path.parent.mkdir(parents=True, exist_ok=True)
    pq.write_table(table, path)
    return path
