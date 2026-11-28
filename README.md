# Osprey

Osprey is a search engine whose every layer is built and measured in one repository:

- a log-structured document store replicated with Raft, checked by deterministic simulation and a linearizability checker;
- a compressed inverted index and vector indexes, served from shards with replicas, deadlines, hedging and versioned rollouts, and tested by killing replicas under load;
- ranking with learned models that ship only after offline evaluation and online experiments (A/B tests and interleaving on simulated users);
- grounded answers in which every sentence cites a passage, with faithfulness measured;
- a research agent whose runs are event-sourced, inspectable step by step and resumable after a crash;
- the same C++ engine compiled to WebAssembly, so the public demo searches about a million passages in the browser.

The corpus is English Wikipedia plus a small, politely crawled part of the web.

## Status

The repository currently holds the build, test and lint setup for the three languages (C++20, Python 3.14 and TypeScript) and the development services (Postgres and Valkey). Subsystems are added one at a time, each with its tests.

## Requirements

Linux (or WSL2 with the repository on the Linux filesystem), Clang 21, CMake 3.28 or newer, Ninja, [vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set, [uv](https://docs.astral.sh/uv/), Node.js 26 and Docker with Compose.

## Getting started

```bash
make setup   # creates .env if missing, installs Python and web dependencies, configures the C++ build
make build
make test
make lint
make up      # starts Postgres and Valkey; make down stops them
```

Use `make` or the CMake presets in `engine/CMakePresets.json`; they carry the compiler choice.

## Licence

Apache-2.0. See [LICENSE](LICENSE) and, for dependencies, [THIRD_PARTY.md](THIRD_PARTY.md).
