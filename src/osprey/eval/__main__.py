import argparse
import json
import logging
import os
import sys
from pathlib import Path

from osprey.corpus.download import ChecksumError, DownloadError, download
from osprey.eval.nq import QuestionDataError, write_nq_splits
from osprey.obs.logging import configure_logging
from osprey.paths import RuntimePathsError, runtime_paths

REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
_NQ_BASE = "https://huggingface.co/datasets/google-research-datasets/nq_open/resolve/main/nq_open"
_NQ_FILES = {
    "train": (
        "train-00000-of-00001.parquet",
        "25d3a544324f900b31ebc05a3a5686bdd5b9b42738133500675c3f20eee7d83a",
    ),
    "validation": (
        "validation-00000-of-00001.parquet",
        "b074bed0bccb56fa1551a8ac1c9c51ce89bc11c7fbb6a9c713b2c33a98531e12",
    ),
}
# Fixed once (see the evaluation-set decision); changing either invalidates every tuned number.
NQ_SPLIT_SEED = 20261128
NQ_TUNE_QUESTIONS = 1000
_log = logging.getLogger("osprey.eval")


def _prepare_nq() -> None:
    data_dir = runtime_paths(os.environ, REPOSITORY_ROOT).data_dir
    raw = data_dir / "raw" / "huggingface" / "google-research-datasets-nq_open"
    paths = {}
    for split, (name, sha256) in _NQ_FILES.items():
        paths[split] = raw / name
        download(f"{_NQ_BASE}/{name}", paths[split], sha256)
    out_dir = data_dir / "eval" / "nq"
    manifest = write_nq_splits(
        paths["train"], paths["validation"], out_dir, NQ_TUNE_QUESTIONS, NQ_SPLIT_SEED
    )
    _log.info("nq splits ready", extra={"out_dir": str(out_dir), "manifest": json.dumps(manifest)})


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="python -m osprey.eval")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser(
        "prepare-nq", help="download NQ-open and write train, dev-tune and dev-report"
    )
    parser.parse_args(argv)
    configure_logging()
    try:
        _prepare_nq()
    except (ChecksumError, DownloadError, OSError, QuestionDataError, RuntimePathsError) as error:
        _log.error(
            "evaluation set preparation failed",
            extra={"error": str(error), "kind": type(error).__name__},
        )
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
