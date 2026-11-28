from pathlib import Path

import pytest

from osprey.paths import RuntimePaths, RuntimePathsError, runtime_paths

REPO = Path("/srv/osprey-search")


def test_runtime_paths_default_to_var_inside_the_repository() -> None:
    assert runtime_paths({}, REPO) == RuntimePaths(
        data_dir=Path("/srv/osprey-search/var/data"),
        models_dir=Path("/srv/osprey-search/var/models"),
    )


def test_runtime_paths_use_absolute_overrides_from_the_environment() -> None:
    environ = {"OSPREY_DATA_DIR": "/mnt/big/data", "OSPREY_MODELS_DIR": "/mnt/big/models"}
    assert runtime_paths(environ, REPO) == RuntimePaths(
        data_dir=Path("/mnt/big/data"), models_dir=Path("/mnt/big/models")
    )


def test_runtime_paths_treat_an_empty_value_as_unset() -> None:
    assert runtime_paths({"OSPREY_DATA_DIR": ""}, REPO).data_dir == Path(
        "/srv/osprey-search/var/data"
    )


@pytest.mark.parametrize("variable", ["OSPREY_DATA_DIR", "OSPREY_MODELS_DIR"])
def test_runtime_paths_reject_relative_overrides(variable: str) -> None:
    with pytest.raises(RuntimePathsError, match=variable):
        runtime_paths({variable: "relative/dir"}, REPO)
