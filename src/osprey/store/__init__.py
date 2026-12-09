"""The Osprey document store: an LSM-tree key-value store implemented in C++."""

from collections.abc import Iterable
from dataclasses import dataclass
from pathlib import Path
from types import TracebackType
from typing import Self

from osprey.store._store import NativeDb

__all__ = [
    "AlreadyExistsError",
    "DataLossError",
    "Db",
    "Health",
    "NotFoundError",
    "StoreError",
    "UnavailableError",
    "WriteBatch",
]

# absl::StatusCode values, which the native module returns with every result.
_OK = 0
_NOT_FOUND = 5
_ALREADY_EXISTS = 6
_UNAVAILABLE = 14
_DATA_LOSS = 15

DEFAULT_WRITE_BUFFER_BYTES = 64 << 20
DEFAULT_BLOCK_CACHE_BYTES = 256 << 20


class StoreError(Exception):
    """A store call failed; `code` is the absl::StatusCode number."""

    def __init__(self, code: int, message: str) -> None:
        super().__init__(message)
        self.code = code


class NotFoundError(StoreError, KeyError):
    """The key, or the database directory, does not exist."""


class AlreadyExistsError(StoreError):
    """The target already holds a database."""


class UnavailableError(StoreError):
    """Another process or handle holds the database."""


class DataLossError(StoreError):
    """Stored bytes failed their checks; the store refused to return them."""


_ERRORS: dict[int, type[StoreError]] = {
    _NOT_FOUND: NotFoundError,
    _ALREADY_EXISTS: AlreadyExistsError,
    _UNAVAILABLE: UnavailableError,
    _DATA_LOSS: DataLossError,
}


def _check(code: int, message: str) -> None:
    if code != _OK:
        raise _ERRORS.get(code, StoreError)(code, message)


class WriteBatch:
    """Puts and deletes applied together: after a crash either all are present or none."""

    def __init__(self) -> None:
        self._records: list[tuple[bool, bytes, bytes]] = []

    def put(self, key: bytes, value: bytes) -> None:
        self._records.append((True, key, value))

    def delete(self, key: bytes) -> None:
        self._records.append((False, key, b""))

    def __len__(self) -> int:
        return len(self._records)


@dataclass(frozen=True)
class Health:
    ok: bool
    files_per_level: list[int]
    bytes_per_level: list[int]
    stall_micros: int
    block_cache_bytes: int


class Db:
    """An open database. Thread-safe; store calls release the GIL."""

    def __init__(self, native: NativeDb) -> None:
        self._native: NativeDb | None = native

    @classmethod
    def open(
        cls,
        path: Path | str,
        *,
        create_if_missing: bool = False,
        write_buffer_bytes: int = DEFAULT_WRITE_BUFFER_BYTES,
        block_cache_bytes: int = DEFAULT_BLOCK_CACHE_BYTES,
    ) -> Self:
        code, message, native = NativeDb.open(
            str(path), create_if_missing, write_buffer_bytes, block_cache_bytes
        )
        _check(code, message)
        if native is None:
            raise StoreError(code, "the native module returned no database")
        return cls(native)

    def _db(self) -> NativeDb:
        if self._native is None:
            raise StoreError(9, "database is closed")
        return self._native

    def get(self, key: bytes) -> bytes:
        code, message, value = self._db().get(key)
        _check(code, message)
        return value

    def multi_get(self, keys: Iterable[bytes]) -> list[bytes | None]:
        code, message, values = self._db().multi_get(list(keys))
        _check(code, message)
        return values

    def put(self, key: bytes, value: bytes, *, sync: bool = False) -> None:
        _check(*self._db().write([(True, key, value)], sync))

    def delete(self, key: bytes, *, sync: bool = False) -> None:
        _check(*self._db().write([(False, key, b"")], sync))

    def write(self, batch: WriteBatch, *, sync: bool = False) -> None:
        _check(*self._db().write(batch._records, sync))

    def scan(self, prefix: bytes = b"", limit: int | None = None) -> list[tuple[bytes, bytes]]:
        """Entries whose keys start with `prefix`, in key order, at most `limit` of them."""
        if limit is not None and limit <= 0:
            return []
        code, message, entries = self._db().scan(prefix, limit or 0)
        _check(code, message)
        return entries

    def checkpoint(self, path: Path | str) -> None:
        _check(*self._db().checkpoint(str(path)))

    def health(self) -> Health:
        stats = self._db().stats()
        return Health(
            ok=True,
            files_per_level=list(stats["files_per_level"]),
            bytes_per_level=list(stats["bytes_per_level"]),
            stall_micros=int(stats["stall_micros"]),
            block_cache_bytes=int(stats["block_cache_bytes"]),
        )

    def close(self) -> None:
        if self._native is not None:
            self._native.close()
            self._native = None

    def __enter__(self) -> Self:
        return self

    def __exit__(
        self,
        exc_type: type[BaseException] | None,
        exc: BaseException | None,
        traceback: TracebackType | None,
    ) -> None:
        self.close()
