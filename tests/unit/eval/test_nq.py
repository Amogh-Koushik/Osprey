import json
from pathlib import Path

import pyarrow as pa
import pyarrow.parquet as pq

from osprey.eval.nq import split_questions, write_nq_splits


def _questions(count: int) -> list[dict[str, object]]:
    return [{"question": f"question {i}", "answer": [f"answer {i}"]} for i in range(count)]


def test_split_is_deterministic_disjoint_and_complete() -> None:
    questions = _questions(50)
    tune, report = split_questions(questions, tune_count=10, seed=5)
    assert (tune, report) == split_questions(questions, tune_count=10, seed=5)
    assert len(tune) == 10
    assert len(report) == 40
    assert {q["question"] for q in tune}.isdisjoint({q["question"] for q in report})
    assert sorted(str(q["question"]) for q in tune + report) == sorted(
        str(q["question"]) for q in questions
    )


def test_a_different_seed_gives_a_different_split() -> None:
    questions = _questions(50)
    assert split_questions(questions, 10, seed=5)[0] != split_questions(questions, 10, seed=6)[0]


def test_writes_splits_and_a_manifest_of_hashes(tmp_path: Path) -> None:
    train = tmp_path / "train.parquet"
    validation = tmp_path / "validation.parquet"
    pq.write_table(pa.Table.from_pylist(_questions(30)), train)
    pq.write_table(pa.Table.from_pylist(_questions(20)), validation)
    out_dir = tmp_path / "nq"
    write_nq_splits(train, validation, out_dir, tune_count=5, seed=1)
    manifest = json.loads((out_dir / "manifest.json").read_text())
    assert manifest["counts"] == {"train": 30, "dev-tune": 5, "dev-report": 15}
    assert set(manifest["sha256"]) == {
        "train.jsonl",
        "dev-tune.jsonl",
        "dev-report.jsonl",
        "source/train.parquet",
        "source/validation.parquet",
    }
    lines = (out_dir / "dev-tune.jsonl").read_text().splitlines()
    assert [sorted(json.loads(line)) for line in lines] == [["answers", "question"]] * 5
