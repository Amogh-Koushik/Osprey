import json
from pathlib import Path

import pytest

from osprey.store.__main__ import main


def run(capsys: pytest.CaptureFixture[str], *args: str) -> tuple[int, str]:
    code = main(list(args))
    return code, capsys.readouterr().out


def test_put_then_get_prints_the_value(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    db = str(tmp_path / "db")
    assert run(capsys, "put", db, "greeting", "hello", "--create")[0] == 0
    assert run(capsys, "get", db, "greeting") == (0, "hello\n")


def test_get_of_a_missing_key_exits_one(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    db = str(tmp_path / "db")
    run(capsys, "put", db, "a", "1", "--create")
    assert run(capsys, "get", db, "absent")[0] == 1


def test_delete_removes_the_key(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    db = str(tmp_path / "db")
    run(capsys, "put", db, "a", "1", "--create")
    assert run(capsys, "delete", db, "a")[0] == 0
    assert run(capsys, "get", db, "a")[0] == 1


def test_scan_prints_tab_separated_entries(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    db = str(tmp_path / "db")
    for key in ["p1", "p2", "q1"]:
        run(capsys, "put", db, key, key.upper(), "--create")
    assert run(capsys, "scan", db, "--prefix", "p") == (0, "p1\tP1\np2\tP2\n")
    assert run(capsys, "scan", db, "--limit", "1") == (0, "p1\tP1\n")


def test_checkpoint_and_health(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    db = str(tmp_path / "db")
    run(capsys, "put", db, "a", "1", "--create")
    assert run(capsys, "checkpoint", db, str(tmp_path / "copy"))[0] == 0
    assert run(capsys, "get", str(tmp_path / "copy"), "a") == (0, "1\n")
    code, out = run(capsys, "health", db)
    assert code == 0
    assert json.loads(out)["ok"] is True


def test_a_store_error_exits_three_with_a_message(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    code = main(["get", str(tmp_path / "missing-db"), "a"])
    assert code == 3
    assert "missing-db" in capsys.readouterr().err
