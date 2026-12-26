<div align="center">

# Quarry

**A columnar SQL engine written from scratch in C++23, with a studio in the browser that shows why a plan was chosen, where an estimate went wrong and which step cost the time.**

[![CI](https://github.com/ayberkaarda/quarry/actions/workflows/ci.yml/badge.svg)](https://github.com/ayberkaarda/quarry/actions/workflows/ci.yml)
[![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

</div>

> **Under construction.** The foundation is done: builds for Windows, Linux and the browser, sanitizers, and the comparison with DuckDB. The engine does not run queries yet. See [Project status](#project-status).

## Project status

| Phase | Scope | Status |
|---|---|---|
| 0 | Builds for three targets, CI, decisions | Done |
| 1 | Parser, binder, scan, filter, simple aggregates, CSV, command line | Next |
| 2 | Joins, grouping, sorting, subqueries | Planned |
| 3 | File format, encodings, zone maps, statistics | Planned |
| 4 | Optimiser with a log of its decisions | Planned |
| 5 | Threads, memory budget, spilling to disk | Planned |
| 6 | Studio in the browser | Planned |
| 7 | Benchmarks against DuckDB, fuzzing, documentation | Planned |

## Build

You need Python 3.12 or newer, Node.js 26.15.1, pnpm 12.30.1, [just](https://just.systems), and Visual Studio 2022 with the C++ tools on Windows or Clang 23 with libc++ on Linux. `just setup` downloads everything else into `tools/`.

```sh
git clone https://github.com/ayberkaarda/quarry.git
cd quarry
just setup
just check
```

## Project structure

```text
quarry/
├── engine/        The engine: parser, optimiser, execution, storage
├── cli/           The program `quarry`
├── wasm/          What the browser build exports
├── studio/        The studio: React, TypeScript
├── tests/unit/    Tests in C++, on all three targets
├── tests/oracle/  Comparison with DuckDB
├── scripts/       Tools, builds, the check of the include graph
└── docs/          Decisions and versions
```

## Documentation

- Decisions: [0001](docs/adr/0001-cpp23-without-dependencies.md) C++23 and no runtime dependencies, [0002](docs/adr/0002-vectorised-push-pipelines.md) vectors pushed through pipelines, [0003](docs/adr/0003-own-file-format.md) own file format, [0004](docs/adr/0004-duckdb-as-the-oracle.md) DuckDB only checks results, [0005](docs/adr/0005-one-engine-for-both.md) one engine for both
- [Small decisions](docs/DECISIONS.md), [versions](docs/versions.md), [ideas for later](docs/BACKLOG.md)

## License

Apache-2.0, see [LICENSE](LICENSE).
