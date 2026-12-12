# Third-party software

Osprey is licensed under Apache-2.0. It uses the following software, each under its own licence. Versions are the ones pinned in `engine/vcpkg.json` (through the vcpkg baseline), `uv.lock`, `web/package-lock.json` and `deploy/compose.yaml`. Datasets are listed at the end and described in [docs/data-and-licences.md](docs/data-and-licences.md). No models are used yet.

## C++ libraries (linked into the engine)

| Component | Version | Licence | Use |
| --- | --- | --- | --- |
| [Abseil](https://github.com/abseil/abseil-cpp) | 20260107.1 | Apache-2.0 | status types, hash containers, mutexes, CRC32C, flags in benchmarks |
| [utf8proc](https://github.com/JuliaStrings/utf8proc) | 2.12.0 | MIT | Unicode normalization, case folding and categories in the analyzer |
| [Snowball libstemmer](https://snowballstem.org) | 3.0.1 (vcpkg port 2025.3.0.1) | BSD-3-Clause | English (Porter2) stemming |
| [zstd](https://github.com/facebook/zstd) | 1.5.7 | BSD-3-Clause (dual-licensed with GPL-2.0; used under BSD) | store block compression |
| [xxHash](https://github.com/Cyan4973/xxHash) | 0.8.4 | BSD-2-Clause | Bloom filter hashing |
| [LZ4](https://github.com/lz4/lz4) | 1.10.0 | BSD-2-Clause | compression benchmark only |
| [LevelDB](https://github.com/google/leveldb) | 2026-03-11 (commit 7ee830d) | BSD-3-Clause | comparison benchmark only, built with the `release-leveldb` preset |
| [Snappy](https://github.com/google/snappy) | 1.2.2 | BSD-3-Clause | LevelDB's compression in the comparison benchmark |
| [Protocol Buffers](https://github.com/protocolbuffers/protobuf) | 6.33.4 | BSD-3-Clause | index segment and manifest metadata; RPC envelopes and service messages |
| [pybind11](https://github.com/pybind/pybind11) | 3.1.0 | BSD-3-Clause | the store's and the index's Python modules |
| [GoogleTest](https://github.com/google/googletest) | 1.18.0 | BSD-3-Clause | unit tests only |
| [Google Benchmark](https://github.com/google/benchmark) | 1.9.5 | Apache-2.0 | benchmarks only |

## Formats

| Component | Version | Licence | Use |
| --- | --- | --- | --- |
| [CIFF](https://github.com/osirrc/ciff) (Common Index File Format) schema | version 1 | Apache-2.0 | `proto/ciff/ciff.proto` follows its message and field definitions so exported indexes load into other engines |

## Python libraries

| Component | Version | Licence | Use |
| --- | --- | --- | --- |
| [Apache Arrow (pyarrow)](https://arrow.apache.org) | 26.0.1 | Apache-2.0 | Parquet reading and writing |
| [PyYAML](https://pyyaml.org) | 6.0.4 | MIT | tier configuration files |

## Web application

| Component | Version | Licence | Use |
| --- | --- | --- | --- |
| [React](https://react.dev) and React DOM | 19.3.1 | MIT | user interface |

## Development and test tools (not shipped)

| Component | Version | Licence |
| --- | --- | --- |
| [vcpkg](https://github.com/microsoft/vcpkg) | 2026.10.16 | MIT |
| [uv](https://github.com/astral-sh/uv) | 0.13.10 | Apache-2.0 or MIT |
| [pytest](https://pytest.org) | 9.2.0 | MIT |
| [mypy](https://mypy-lang.org) | 2.4.1 | MIT |
| [Ruff](https://github.com/astral-sh/ruff) | 0.17.6 | MIT |
| [TypeScript](https://www.typescriptlang.org) | 6.0.3 | Apache-2.0 |
| [Vite](https://vite.dev) and @vitejs/plugin-react | 8.4.0, 6.3.0 | MIT |
| [Vitest](https://vitest.dev) | 5.1.2 | MIT |
| [jsdom](https://github.com/jsdom/jsdom) | 31.0.1 | MIT |
| Testing Library (dom, react, jest-dom, user-event) | 10.4.2, 16.3.3, 8.0.0, 14.6.13 | MIT |
| [ESLint](https://eslint.org), @eslint/js, eslint-plugin-react-hooks, globals | 10.16.0, 10.0.1, 7.1.1, 17.14.0 | MIT |
| [typescript-eslint](https://typescript-eslint.io) | 8.74.0 | MIT |
| [Prettier](https://prettier.io) | 3.10.1 | MIT |
| @types/react, @types/react-dom | 19.3.3, 19.3.0 | MIT |
| pyarrow-stubs | 20.0.0.20260819 | BSD-2-Clause |
| types-PyYAML | 6.0.12.20261113 | Apache-2.0 |

## Services (container images, run separately)

| Component | Image | Licence |
| --- | --- | --- |
| [PostgreSQL](https://www.postgresql.org) | `postgres:19.0-trixie` | PostgreSQL Licence |
| [Valkey](https://valkey.io) | `valkey/valkey:9.2.1-trixie` | BSD-3-Clause |

## Datasets (downloaded by scripts, never stored in the repository)

| Dataset | Snapshot | Licence |
| --- | --- | --- |
| [wikimedia/wikipedia](https://huggingface.co/datasets/wikimedia/wikipedia) `20231101.en` | 2023-11-01 | CC BY-SA 3.0 and GFDL |
| [NQ-open](https://huggingface.co/datasets/google-research-datasets/nq_open) | as published | CC BY-SA 3.0 |
