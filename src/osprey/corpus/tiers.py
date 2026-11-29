import re
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import yaml

_SHA256 = re.compile(r"^[0-9a-f]{64}$")


class TierConfigError(ValueError):
    """Raised when a tier config file is missing a field or has an invalid value."""


@dataclass(frozen=True, slots=True)
class RemoteFile:
    name: str
    sha256: str


@dataclass(frozen=True, slots=True)
class HubSource:
    dataset: str
    snapshot: str
    base_url: str
    files: tuple[RemoteFile, ...]

    def url(self, file: RemoteFile) -> str:
        return f"{self.base_url}/{self.snapshot}/{file.name}"


@dataclass(frozen=True, slots=True)
class SyntheticSource:
    files: int
    articles_per_file: int


@dataclass(frozen=True, slots=True)
class TierConfig:
    name: str
    seed: int
    articles: int | None
    source: HubSource | SyntheticSource


def _require(mapping: dict[str, Any], key: str, kind: type, path: Path) -> Any:
    value = mapping.get(key)
    if not isinstance(value, kind):
        raise TierConfigError(f"{path}: {key} must be a {kind.__name__}, got {value!r}")
    return value


def _hub_source(raw: dict[str, Any], path: Path) -> HubSource:
    files = []
    for entry in _require(raw, "files", list, path):
        name = _require(entry, "name", str, path)
        sha256 = _require(entry, "sha256", str, path)
        if not _SHA256.match(sha256):
            raise TierConfigError(f"{path}: sha256 of {name} is not 64 lowercase hex digits")
        files.append(RemoteFile(name=name, sha256=sha256))
    return HubSource(
        dataset=_require(raw, "dataset", str, path),
        snapshot=_require(raw, "snapshot", str, path),
        base_url=_require(raw, "base_url", str, path).rstrip("/"),
        files=tuple(files),
    )


def load_tier(path: Path) -> TierConfig:
    raw = yaml.safe_load(path.read_text())
    if not isinstance(raw, dict):
        raise TierConfigError(f"{path}: expected a mapping at the top level")
    source_raw = _require(raw, "source", dict, path)
    kind = source_raw.get("kind")
    source: HubSource | SyntheticSource
    if kind == "huggingface":
        source = _hub_source(source_raw, path)
    elif kind == "synthetic":
        source = SyntheticSource(
            files=_require(source_raw, "files", int, path),
            articles_per_file=_require(source_raw, "articles_per_file", int, path),
        )
    else:
        raise TierConfigError(f"{path}: source kind must be huggingface or synthetic, got {kind!r}")
    articles = raw.get("articles")
    if articles is not None and not isinstance(articles, int):
        raise TierConfigError(f"{path}: articles must be an integer or absent")
    return TierConfig(
        name=_require(raw, "name", str, path),
        seed=_require(raw, "seed", int, path),
        articles=articles,
        source=source,
    )
