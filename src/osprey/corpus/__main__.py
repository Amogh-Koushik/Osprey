import argparse
import json
import logging
import os
import sys
from dataclasses import asdict
from pathlib import Path

from osprey.corpus.download import ChecksumError, DownloadError, download
from osprey.corpus.keys import KeyRangeError
from osprey.corpus.pipeline import SourceDataError, build_corpus
from osprey.corpus.popularity import write_popularity
from osprey.corpus.synthetic import write_synthetic_source
from osprey.corpus.tiers import HubSource, TierConfig, TierConfigError, load_tier
from osprey.obs.logging import configure_logging
from osprey.paths import RuntimePathsError, runtime_paths

REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
_log = logging.getLogger("osprey.corpus")
_CLICKSTREAM_BASE = "https://dumps.wikimedia.org/other/clickstream"
# Three months smooth out one-off spikes (see the popularity decision).
CLICKSTREAM_MONTHS = ("2026-08", "2026-09", "2026-10")


def _fetch_sources(tier: TierConfig, raw_dir: Path) -> tuple[list[Path], dict[str, str]]:
    if isinstance(tier.source, HubSource):
        source = tier.source
        directory = raw_dir / "huggingface" / source.dataset.replace("/", "-") / source.snapshot
        paths = []
        for file in source.files:
            path = directory / file.name
            _log.info("fetching source file", extra={"file": file.name})
            download(source.url(file), path, file.sha256)
            paths.append(path)
        description = {"dataset": source.dataset, "snapshot": source.snapshot}
        return paths, description
    directory = raw_dir / "synthetic" / f"seed-{tier.seed}"
    paths = [
        write_synthetic_source(
            directory / f"part-{i:05d}.parquet",
            articles=tier.source.articles_per_file,
            seed=tier.seed * 1000 + i,
            first_page_id=1 + i * tier.source.articles_per_file,
        )
        for i in range(tier.source.files)
    ]
    return paths, {"dataset": "synthetic", "snapshot": f"seed-{tier.seed}"}


def _build(tier_name: str) -> None:
    tier = load_tier(REPOSITORY_ROOT / "configs" / "tiers" / f"{tier_name.lower()}.yaml")
    paths = runtime_paths(os.environ, REPOSITORY_ROOT)
    sources, description = _fetch_sources(tier, paths.data_dir / "raw")
    out_dir = paths.data_dir / "corpus" / tier.name
    stats = build_corpus(sources, out_dir, tier.articles, tier.seed, description)
    summary = {k: v for k, v in asdict(stats).items() if not k.endswith("histogram")}
    _log.info("corpus ready", extra={"tier": tier.name, "out_dir": str(out_dir), **summary})


def _popularity() -> None:
    data_dir = runtime_paths(os.environ, REPOSITORY_ROOT).data_dir
    months = []
    hashes = {}
    for month in CLICKSTREAM_MONTHS:
        name = f"clickstream-enwiki-{month}.tsv.gz"
        path = data_dir / "raw" / "clickstream" / name
        _log.info("fetching clickstream", extra={"file": name})
        # Wikimedia publishes no checksums for clickstream; the hash is recorded instead.
        hashes[name] = download(f"{_CLICKSTREAM_BASE}/{month}/{name}", path, None)
        months.append(path)
    out = (
        data_dir
        / "popularity"
        / f"clickstream-{CLICKSTREAM_MONTHS[0]}-to-{CLICKSTREAM_MONTHS[-1]}.parquet"
    )
    titles = write_popularity(months, out)
    manifest = out.with_suffix(".manifest.json")
    manifest.write_text(
        json.dumps(
            {"months": list(CLICKSTREAM_MONTHS), "sha256": hashes, "titles": titles}, indent=2
        )
    )
    _log.info(
        "popularity ready", extra={"out": str(out), "titles": titles, "sha256": json.dumps(hashes)}
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="python -m osprey.corpus")
    commands = parser.add_subparsers(dest="command", required=True)
    build = commands.add_parser(
        "build", help="download the sources of a tier and build its passages"
    )
    build.add_argument(
        "--tier", required=True, help="tier name, matching configs/tiers/<name>.yaml"
    )
    commands.add_parser("popularity", help="sum three months of clickstream into clicks per title")
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    configure_logging()
    try:
        if args.command == "popularity":
            _popularity()
        else:
            _build(args.tier)
    except (
        ChecksumError,
        DownloadError,
        KeyRangeError,
        OSError,
        RuntimePathsError,
        SourceDataError,
        TierConfigError,
    ) as error:
        _log.error("corpus build failed", extra={"error": str(error), "kind": type(error).__name__})
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
