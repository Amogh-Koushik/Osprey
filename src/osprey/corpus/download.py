import hashlib
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

_CHUNK_BYTES = 1 << 20
_USER_AGENT = "osprey-corpus/0.1"


class ChecksumError(RuntimeError):
    """Raised when a downloaded or existing file does not match its expected SHA-256."""


class DownloadError(RuntimeError):
    """Raised when the server answers a resumed request in a way that cannot be continued."""


def sha256_of(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while chunk := stream.read(_CHUNK_BYTES):
            digest.update(chunk)
    return digest.hexdigest()


# Plain HTTP only to this machine, for tests; urllib would otherwise also open file:// paths.
_LOOPBACK_HOSTS = frozenset({"127.0.0.1", "localhost", "::1"})


def _check_url(url: str) -> None:
    parts = urllib.parse.urlsplit(url)
    if parts.scheme == "https" or (parts.scheme == "http" and parts.hostname in _LOOPBACK_HOSTS):
        return
    raise DownloadError(f"{url}: refusing a URL that is not https")


def _fetch(url: str, partial: Path, timeout_s: float) -> None:
    offset = partial.stat().st_size if partial.exists() else 0
    headers = {"User-Agent": _USER_AGENT}
    if offset:
        headers["Range"] = f"bytes={offset}-"
    request = urllib.request.Request(url, headers=headers)  # noqa: S310 (_check_url allows only https)
    try:
        # _check_url has limited the scheme; semgrep's dynamic-URL rule cannot see that.
        # nosemgrep
        with urllib.request.urlopen(request, timeout=timeout_s) as response:  # noqa: S310 (checked above)
            if offset and response.status == 200:
                # The server ignored the range, so the body starts at byte 0.
                offset = 0
            elif offset and response.status != 206:
                status = response.status
                raise DownloadError(f"{url}: unexpected status {status} for a resumed request")
            with partial.open("ab" if offset else "wb") as out:
                while chunk := response.read(_CHUNK_BYTES):
                    out.write(chunk)
    except urllib.error.HTTPError as error:
        # 416 means the partial file already holds every byte; the checksum decides.
        if error.code != 416:
            raise


def download(url: str, destination: Path, sha256: str | None, timeout_s: float = 60.0) -> str:
    """Downloads `url` to `destination`, resuming a partial download, and returns its SHA-256.

    When the publisher provides a checksum, a mismatch raises ChecksumError; when it does not
    (sha256 is None), the returned hash is what callers record to detect later changes.
    """
    _check_url(url)
    if destination.exists():
        actual = sha256_of(destination)
        if sha256 is not None and actual != sha256:
            raise ChecksumError(f"{destination} exists but its SHA-256 differs from {sha256}")
        return actual
    destination.parent.mkdir(parents=True, exist_ok=True)
    partial = destination.with_name(destination.name + ".part")
    _fetch(url, partial, timeout_s)
    actual = sha256_of(partial)
    if sha256 is not None and actual != sha256:
        partial.unlink()
        raise ChecksumError(f"{url}: SHA-256 {actual} does not match the expected {sha256}")
    partial.replace(destination)
    return actual
