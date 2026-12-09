"""Command-line access to a store: python -m osprey.store <command> <database> ..."""

import argparse
import dataclasses
import json
import sys
from collections.abc import Sequence

from osprey.store import Db, NotFoundError, StoreError

# Exit codes: 0 success, 1 the key does not exist, 2 bad arguments (argparse), 3 store error.
_MISSING_KEY = 1
_STORE_ERROR = 3


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="python -m osprey.store", description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    put = commands.add_parser("put", help="write one key")
    put.add_argument("db")
    put.add_argument("key")
    put.add_argument("value")
    put.add_argument("--sync", action="store_true", help="wait until the write is durable")
    put.add_argument("--create", action="store_true", help="create the database if missing")
    get = commands.add_parser("get", help="print one value")
    get.add_argument("db")
    get.add_argument("key")
    delete = commands.add_parser("delete", help="delete one key")
    delete.add_argument("db")
    delete.add_argument("key")
    delete.add_argument("--sync", action="store_true")
    scan = commands.add_parser("scan", help="print entries as key<TAB>value lines")
    scan.add_argument("db")
    scan.add_argument("--prefix", default="")
    scan.add_argument("--limit", type=int, default=None)
    checkpoint = commands.add_parser("checkpoint", help="copy the database to a new directory")
    checkpoint.add_argument("db")
    checkpoint.add_argument("target")
    health = commands.add_parser("health", help="print level shape and counters as JSON")
    health.add_argument("db")
    return parser


def _text(raw: bytes) -> str:
    # Keys and values are bytes; anything not UTF-8 is shown escaped rather than lost.
    return raw.decode("utf-8", errors="backslashreplace")


def _run(args: argparse.Namespace) -> int:
    with Db.open(args.db, create_if_missing=getattr(args, "create", False)) as db:
        if args.command == "put":
            db.put(args.key.encode(), args.value.encode(), sync=args.sync)
        elif args.command == "get":
            try:
                value = db.get(args.key.encode())
            except NotFoundError:
                return _MISSING_KEY
            print(_text(value))
        elif args.command == "delete":
            db.delete(args.key.encode(), sync=args.sync)
        elif args.command == "scan":
            for key, value in db.scan(prefix=args.prefix.encode(), limit=args.limit):
                print(f"{_text(key)}\t{_text(value)}")
        elif args.command == "checkpoint":
            db.checkpoint(args.target)
        elif args.command == "health":
            print(json.dumps(dataclasses.asdict(db.health())))
    return 0


def main(argv: Sequence[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    try:
        return _run(args)
    except StoreError as error:
        print(f"{args.db}: {error}", file=sys.stderr)
        return _STORE_ERROR


if __name__ == "__main__":
    sys.exit(main())
