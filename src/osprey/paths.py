from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path

DATA_DIR_VARIABLE = "OSPREY_DATA_DIR"
MODELS_DIR_VARIABLE = "OSPREY_MODELS_DIR"


class RuntimePathsError(ValueError):
    """Raised when an environment variable names an unusable directory."""


@dataclass(frozen=True, slots=True)
class RuntimePaths:
    data_dir: Path
    models_dir: Path


def runtime_paths(environ: Mapping[str, str], repo_root: Path) -> RuntimePaths:
    return RuntimePaths(
        data_dir=_directory(environ, DATA_DIR_VARIABLE, repo_root / "var" / "data"),
        models_dir=_directory(environ, MODELS_DIR_VARIABLE, repo_root / "var" / "models"),
    )


def _directory(environ: Mapping[str, str], variable: str, default: Path) -> Path:
    value = environ.get(variable, "")
    if not value:
        return default
    path = Path(value)
    # A relative path would resolve against whichever directory a process happens to start in.
    if not path.is_absolute():
        raise RuntimePathsError(f"{variable} must be an absolute path, got {value!r}")
    return path
