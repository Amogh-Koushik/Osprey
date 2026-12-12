# Entry points for building, testing and running Osprey; each target calls the native tool.
SHELL := /bin/bash
.SHELLFLAGS := -euo pipefail -c

# .env holds local settings such as the data folders; it is optional so a fresh clone still works.
-include .env
export OSPREY_DATA_DIR OSPREY_MODELS_DIR

VCPKG_ROOT ?= $(HOME)/vcpkg
export VCPKG_ROOT
PRESET ?= debug
TIER ?= S
COMPOSE := docker compose --env-file .env --file deploy/compose.yaml --profile dev
CLANG_FORMAT := clang-format-21
CPP_SOURCES := git ls-files --cached --others --exclude-standard -- 'engine/*.cc' 'engine/*.h'

.PHONY: setup build store-ext test lint fmt up down corpus eval-sets popularity

setup: .env
	uv sync --locked
	npm --prefix web ci
	cd engine && cmake --preset $(PRESET)

# Generated once per checkout; token_urlsafe output contains no characters special to sed.
.env:
	sed "s|^OSPREY_POSTGRES_PASSWORD=.*|OSPREY_POSTGRES_PASSWORD=$$(python3 -c 'import secrets; print(secrets.token_urlsafe(24))')|" .env.example > $@

build:
	cd engine && cmake --build --preset $(PRESET)
	npm --prefix web run build

# The store's Python module, built against the project's own interpreter and copied into its
# package so `import osprey.store` finds it.
store-ext:
	cd engine && cmake --preset python -DPython_EXECUTABLE=$(CURDIR)/.venv/bin/python \
		-Dpybind11_DIR="$$($(CURDIR)/.venv/bin/python -m pybind11 --cmakedir)"
	cd engine && cmake --build --preset python --target _store
	cp build/python/_store.*.so src/osprey/store/

test: store-ext
	cd engine && ctest --preset $(PRESET)
	uv run pytest
	npm --prefix web test

lint:
	$(CPP_SOURCES) | xargs $(CLANG_FORMAT) --dry-run --Werror
	run-clang-tidy-21 -quiet -p build/$(PRESET) 'engine/(src|tests|tools)/'
	uv run ruff check .
	uv run ruff format --check .
	uv run mypy
	npm --prefix web run lint

fmt:
	$(CPP_SOURCES) | xargs $(CLANG_FORMAT) -i
	uv run ruff format .
	npm --prefix web run format

up: .env
	$(COMPOSE) up --detach --wait

down:
	$(COMPOSE) down

corpus:
	uv run python -m osprey.corpus build --tier $(TIER)

eval-sets:
	uv run python -m osprey.eval prepare-nq

popularity:
	uv run python -m osprey.corpus popularity
