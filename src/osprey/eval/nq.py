import hashlib
import json
import random
from collections.abc import Sequence
from pathlib import Path

import pyarrow.parquet as pq

Question = dict[str, object]


class QuestionDataError(ValueError):
    """Raised when a question has no question text or no answer list."""


def _read_questions(path: Path) -> list[Question]:
    table = pq.read_table(path, columns=["question", "answer"])
    questions: list[Question] = []
    for question, answers in zip(
        table.column("question").to_pylist(), table.column("answer").to_pylist(), strict=True
    ):
        if question is None or answers is None:
            raise QuestionDataError(f"{path}: a row has no question or no answers")
        questions.append({"question": question, "answers": list(answers)})
    return questions


def split_questions(
    questions: Sequence[Question], tune_count: int, seed: int
) -> tuple[list[Question], list[Question]]:
    # Shuffle a copy of the indices so the input order (and the split) never depends on the caller.
    order = list(range(len(questions)))
    random.Random(seed).shuffle(order)  # noqa: S311 (a seeded split, not security)
    tune = [questions[i] for i in sorted(order[:tune_count])]
    report = [questions[i] for i in sorted(order[tune_count:])]
    return tune, report


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _write_jsonl(path: Path, questions: Sequence[Question]) -> None:
    temporary = path.with_name(path.name + ".tmp")
    with temporary.open("w", encoding="utf-8") as out:
        for question in questions:
            out.write(json.dumps(question, ensure_ascii=False) + "\n")
    temporary.replace(path)


def write_nq_splits(
    train: Path, validation: Path, out_dir: Path, tune_count: int, seed: int
) -> dict[str, object]:
    """Writes train, dev-tune and dev-report as JSON lines plus a manifest of counts and hashes."""
    out_dir.mkdir(parents=True, exist_ok=True)
    tune, report = split_questions(_read_questions(validation), tune_count, seed)
    splits = {"train": _read_questions(train), "dev-tune": tune, "dev-report": report}
    for name, questions in splits.items():
        _write_jsonl(out_dir / f"{name}.jsonl", questions)
    manifest: dict[str, object] = {
        "seed": seed,
        "counts": {name: len(questions) for name, questions in splits.items()},
        "sha256": {
            **{f"{name}.jsonl": _sha256(out_dir / f"{name}.jsonl") for name in splits},
            "source/train.parquet": _sha256(train),
            "source/validation.parquet": _sha256(validation),
        },
    }
    (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest
