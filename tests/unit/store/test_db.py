from pathlib import Path

import pytest

from osprey.store import Db, NotFoundError, StoreError, WriteBatch


@pytest.fixture
def db(tmp_path: Path) -> Db:
    return Db.open(tmp_path / "db", create_if_missing=True)


def test_put_get_and_delete_round_trip(db: Db) -> None:
    db.put(b"a", b"1")
    db.put(b"b", b"2")
    db.delete(b"a")
    assert db.get(b"b") == b"2"
    with pytest.raises(NotFoundError):
        db.get(b"a")


def test_keys_and_values_are_arbitrary_bytes(db: Db) -> None:
    key = bytes(range(256))
    value = b"\x00" * 1000 + b"\xff"
    db.put(key, value)
    assert db.get(key) == value


def test_multi_get_returns_none_for_missing_keys(db: Db) -> None:
    db.put(b"x", b"1")
    db.put(b"z", b"3")
    assert db.multi_get([b"x", b"y", b"z"]) == [b"1", None, b"3"]


def test_a_batch_is_applied_together(db: Db) -> None:
    batch = WriteBatch()
    batch.put(b"k1", b"v1")
    batch.put(b"k2", b"v2")
    batch.delete(b"k1")
    db.write(batch, sync=True)
    assert db.multi_get([b"k1", b"k2"]) == [None, b"v2"]


def test_scan_honours_prefix_and_limit(db: Db) -> None:
    for i in range(20):
        db.put(f"p{i:02d}".encode(), str(i).encode())
        db.put(f"q{i:02d}".encode(), b"other")
    assert db.scan(prefix=b"p", limit=3) == [(b"p00", b"0"), (b"p01", b"1"), (b"p02", b"2")]
    assert len(db.scan(prefix=b"p")) == 20
    assert len(db.scan()) == 40


def test_data_survives_close_and_reopen(tmp_path: Path) -> None:
    path = tmp_path / "db"
    with Db.open(path, create_if_missing=True) as first:
        first.put(b"kept", b"yes", sync=True)
    with Db.open(path) as second:
        assert second.get(b"kept") == b"yes"


def test_opening_a_missing_database_without_create_fails(tmp_path: Path) -> None:
    with pytest.raises(NotFoundError):
        Db.open(tmp_path / "absent")


def test_a_second_open_of_the_same_directory_is_refused(db: Db, tmp_path: Path) -> None:
    with pytest.raises(StoreError):
        Db.open(tmp_path / "db")


def test_checkpoint_opens_as_its_own_database(db: Db, tmp_path: Path) -> None:
    db.put(b"before", b"1")
    db.checkpoint(tmp_path / "copy")
    db.put(b"after", b"2")
    with Db.open(tmp_path / "copy") as copy:
        assert copy.scan() == [(b"before", b"1")]


def test_health_reports_levels_and_counters(db: Db) -> None:
    db.put(b"a", b"1")
    health = db.health()
    assert health.ok
    assert len(health.files_per_level) == 7
    assert health.stall_micros >= 0


def test_a_closed_database_refuses_calls(tmp_path: Path) -> None:
    db = Db.open(tmp_path / "db", create_if_missing=True)
    db.close()
    with pytest.raises(StoreError):
        db.get(b"a")
