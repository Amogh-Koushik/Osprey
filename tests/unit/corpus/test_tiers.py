from pathlib import Path

import pytest

from osprey.corpus.tiers import HubSource, SyntheticSource, TierConfigError, load_tier

REPOSITORY = Path(__file__).resolve().parents[3]


def test_loads_the_checked_in_tiers() -> None:
    small = load_tier(REPOSITORY / "configs" / "tiers" / "s.yaml")
    assert small.name == "S"
    assert small.articles == 20_000
    assert isinstance(small.source, HubSource)
    assert len(small.source.files) == 9
    assert all(len(f.sha256) == 64 for f in small.source.files)
    ci = load_tier(REPOSITORY / "configs" / "tiers" / "ci.yaml")
    assert isinstance(ci.source, SyntheticSource)
    assert ci.articles is None


def test_rejects_a_config_with_an_unknown_source_kind(tmp_path: Path) -> None:
    path = tmp_path / "x.yaml"
    path.write_text("name: X\nseed: 1\nsource:\n  kind: ftp\n")
    with pytest.raises(TierConfigError, match="kind"):
        load_tier(path)


def test_rejects_a_checksum_that_is_not_sha256(tmp_path: Path) -> None:
    path = tmp_path / "x.yaml"
    path.write_text(
        "name: X\nseed: 1\nsource:\n  kind: huggingface\n  dataset: d\n  snapshot: s\n"
        "  base_url: https://example.org\n  files:\n    - name: a.parquet\n      sha256: abc\n"
    )
    with pytest.raises(TierConfigError, match="sha256"):
        load_tier(path)
