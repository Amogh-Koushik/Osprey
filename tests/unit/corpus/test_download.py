import hashlib
import threading
from collections.abc import Iterator
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import ClassVar

import pytest

from osprey.corpus.download import ChecksumError, DownloadError, download

PAYLOAD = bytes(range(256)) * 400
PAYLOAD_SHA256 = hashlib.sha256(PAYLOAD).hexdigest()


class _RangeHandler(BaseHTTPRequestHandler):
    honour_range: ClassVar[bool] = True
    requests_seen: ClassVar[list[str | None]] = []

    def do_GET(self) -> None:
        requested = self.headers.get("Range")
        type(self).requests_seen.append(requested)
        start = 0
        if requested and type(self).honour_range:
            start = int(requested.removeprefix("bytes=").split("-")[0])
        body = PAYLOAD[start:]
        self.send_response(206 if start else 200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format: str, *args: object) -> None:
        del format, args


@pytest.fixture
def server() -> Iterator[str]:
    _RangeHandler.honour_range = True
    _RangeHandler.requests_seen = []
    httpd = ThreadingHTTPServer(("127.0.0.1", 0), _RangeHandler)
    thread = threading.Thread(target=httpd.serve_forever, daemon=True)
    thread.start()
    yield f"http://127.0.0.1:{httpd.server_address[1]}/file.bin"
    httpd.shutdown()
    httpd.server_close()
    thread.join()


def test_downloads_and_verifies_a_file(server: str, tmp_path: Path) -> None:
    destination = tmp_path / "file.bin"
    download(server, destination, PAYLOAD_SHA256)
    assert destination.read_bytes() == PAYLOAD
    assert not (tmp_path / "file.bin.part").exists()


def test_resumes_from_a_partial_file(server: str, tmp_path: Path) -> None:
    (tmp_path / "file.bin.part").write_bytes(PAYLOAD[:1000])
    download(server, tmp_path / "file.bin", PAYLOAD_SHA256)
    assert (tmp_path / "file.bin").read_bytes() == PAYLOAD
    assert _RangeHandler.requests_seen == ["bytes=1000-"]


def test_restarts_when_the_server_ignores_the_range(server: str, tmp_path: Path) -> None:
    _RangeHandler.honour_range = False
    (tmp_path / "file.bin.part").write_bytes(PAYLOAD[:1000])
    download(server, tmp_path / "file.bin", PAYLOAD_SHA256)
    assert (tmp_path / "file.bin").read_bytes() == PAYLOAD


def test_a_complete_verified_file_is_not_downloaded_again(server: str, tmp_path: Path) -> None:
    (tmp_path / "file.bin").write_bytes(PAYLOAD)
    download(server, tmp_path / "file.bin", PAYLOAD_SHA256)
    assert _RangeHandler.requests_seen == []


def test_a_checksum_mismatch_raises_and_discards_the_partial_file(
    server: str, tmp_path: Path
) -> None:
    with pytest.raises(ChecksumError):
        download(server, tmp_path / "file.bin", "0" * 64)
    assert not (tmp_path / "file.bin").exists()
    assert not (tmp_path / "file.bin.part").exists()


def test_without_a_published_checksum_returns_the_hash_of_what_it_downloaded(
    server: str, tmp_path: Path
) -> None:
    assert download(server, tmp_path / "file.bin", None) == PAYLOAD_SHA256
    assert (tmp_path / "file.bin").read_bytes() == PAYLOAD


@pytest.mark.parametrize(
    "url",
    ["file:///etc/passwd", "http://example.org/file.bin", "ftp://example.org/file.bin"],
)
def test_only_https_or_loopback_http_urls_are_fetched(url: str, tmp_path: Path) -> None:
    with pytest.raises(DownloadError, match="refusing"):
        download(url, tmp_path / "file.bin", None)
    assert not (tmp_path / "file.bin").exists()
