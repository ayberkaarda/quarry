<div align="center">

# Quarry

**A columnar SQL engine written from scratch in C++23, with a studio in the browser that shows why a plan was chosen, where an estimate went wrong and which step cost the time.**

English | [Türkçe](README.tr.md)

[![CI](https://github.com/ayberkaarda/quarry/actions/workflows/ci.yml/badge.svg)](https://github.com/ayberkaarda/quarry/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/ayberkaarda/quarry)](https://github.com/ayberkaarda/quarry/releases/latest)
[![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

**[Open the studio](https://ayberkaarda.github.io/quarry/)**: it runs in your browser, and nothing you type or load leaves it.

<img src="docs/screenshots/en/01-studio.png" alt="Quarry Studio after a query over four tables: the plan is drawn as black bars as high as their time, joined by bands as wide as their rows. The join with tracks is the slowest step; 7,228 rows were expected and 132,853 came, so the bands above it are orange" width="900">

</div>

> **Version 1.0.0.** The engine, the command line and the studio are complete within the scope below. It is a project to learn from and not a replacement for DuckDB, which is faster in every query measured here. Two targets were not reached: the speed-up of one query with 8 threads, and a quick cancel while files are written. The studio has not been tried on a real phone, with a screen reader or on a slow laptop. See [Known limitations](#known-limitations).

**Worth a look:**

- **The plan is the picture.** Height is time, width is rows. Grey rows were expected, orange ones were not, and the black core inside shows how many the engine had expected. A wrong estimate also has a shape and a number, so nothing depends on colour alone.
- **The orders that lost.** For each query the optimiser keeps the join orders that it did not take, with their cost and the reason. Force one, and its measured time stands next to the chosen one ([the optimiser](docs/internals/optimiser.md)).
- **Checked with a second engine.** The 22 queries derived from TPC-H and randomly written ones are compared with DuckDB, with one and with several threads, with vectors of a few rows and with almost no memory. An hour with 68,040 random queries found no mistake; earlier runs found two, which are fixed ([all results](docs/benchmarks/fuzzing.md)). [Differences on purpose](docs/sql/README.md#different-from-duckdb-on-purpose) are listed. DuckDB only checks; no code comes from it ([ADR-0004](docs/adr/0004-duckdb-as-the-oracle.md)).
- **One engine, two places.** The same C++ runs natively on all cores and as 0.83 MB of WebAssembly in the browser. Its only dependency is the standard library ([ADR-0005](docs/adr/0005-one-engine-for-both.md)).
- **A limit for the memory that holds.** `--memory 16MB` still finishes the two largest queries at scale factor 1: joins, aggregates and sorts write parts of their rows to temporary files ([execution](docs/internals/execution.md#memory)).
- **The same answer every time.** Neither the threads nor the memory nor the size of a vector change a result or its order; only a sum of `DOUBLE` can have other last digits ([ADR-0007](docs/adr/0007-morsels-and-order.md)).
- **Losses are published.** Every query has its time next to DuckDB's, and what was missed is in [the table](#benchmarks).

## Demo

<img src="docs/screenshots/demo.png" alt="Recording of the studio: a query runs and its plan appears with one join as the slowest step, the view Why this plan opens with six join orders, one that lost is forced and takes twice as long, and the view Stages shows how three conditions moved into the scans" width="900">

Recorded from the built studio in a browser without a window. The pointer was drawn into the pictures, which stay longer than the answers take.

## Features

- **SQL.** Joins of every kind, grouping, `HAVING`, `DISTINCT`, `WITH`, `UNION ALL`, `ORDER BY`, `LIMIT` and `OFFSET`, and correlated subqueries that become joins ([the whole list](docs/sql/README.md)).
- **Types.** Whole numbers of 32 and 64 bits, exact decimals with up to 38 digits, `DOUBLE`, dates, timestamps, UTF-8 texts and `NULL`.
- **Cost-based optimiser.** Statistics of each column, five kinds of rewrite rules, and dynamic programming over all bushy join orders up to 12 tables.
- **Vectorised and parallel execution.** Up to 2,048 rows at once. Workers take small parts of a table, so a fast one takes more of them.
- **One file per database.** Columns are stored with a dictionary, run lengths or few bits for each number, with a checksum for each part. Parts that cannot have a matching row are skipped.
- **CSV files.** Types are found from the first records. Every row that does not fit is named with its line and the reason, and none is left out silently.
- **Errors that help.** Each one points to the place in the query, and a wrong name comes with the closest right one.
- **A studio** with an editor, the plan, the join orders, every stage from the text to the plan, and a timeline of the workers. It opens plans that the command line has written, and works offline after the first visit.
- **English and Turkish**, both complete, for keyboard and mouse, checked with axe in the browser tests.

Not in this version: transactions, `UPDATE` and `DELETE`, indexes, window functions, a server, users and permissions, Parquet, and execution on several computers.

## Architecture

```mermaid
flowchart LR
  subgraph Front["Text to plan"]
    SQL["Lexer and parser<br/>engine/sql"]
    BIND["Names, types, subqueries<br/>engine/bind"]
    OPT["Rules, estimates, join orders<br/>engine/opt"]
  end
  EXEC["Pipelines and workers<br/>engine/exec"]
  STORE[("Tables, statistics, .qry file<br/>engine/storage")]
  API["Database, plan as JSON<br/>engine/api"]
  CLI["Command line<br/>cli"]
  WASM["WebAssembly<br/>wasm"]
  STUDIO["Studio in the browser<br/>studio"]

  CLI --> API
  STUDIO <-- "worker, JSON" --> WASM
  WASM --> API
  API --> SQL --> BIND --> OPT --> EXEC
  STORE -- "statistics" --> OPT
  STORE <-- "columns" --> EXEC
  API -. "plan, decisions, times" .-> STUDIO
```

Includes only point downwards, and a script in CI fails if one does not.

**What happens to a query**

```mermaid
sequenceDiagram
  participant S as Studio
  participant E as Engine
  participant O as Optimiser
  participant W as Workers
  S->>E: text of the query
  E->>O: plan with names and types
  O->>O: rewrite, estimate, compare join orders
  O-->>E: cheapest plan, and the log of what lost
  loop pipeline by pipeline
    E->>W: parts of a table
    W-->>E: rows, times, memory
  end
  E-->>S: rows, plan with estimates and measurements
  S->>E: the same query with an order that lost
  E-->>S: its measured time
```

The plan travels as JSON with [a schema](schema/plan.schema.json), and the types of the studio are made from it. How the parts work is described in [docs/internals](docs/internals/README.md).

## Screenshots

Taken from the built studio with its invented data about radio stations. The script behind them is [studio/scripts/pictures.ts](studio/scripts/pictures.ts).

### Why this plan?

All six join orders with their predicted costs. The dearest one was forced: it takes twice as long, because more rows pass through the middle of its plan.

![Two plans next to each other, the chosen one and a forced one, with a table of six join orders](docs/screenshots/en/02-why.png)

### Stages

From the text through the syntax tree and the rules to the plan that runs, line by line. Here three conditions move into the scans.

![Five columns from the text of the query to the physical plan, with arrows from three conditions to the scans that they moved into](docs/screenshots/en/03-stages.png)

### Timeline

A plan from the command line with eight workers, above the run in the browser with one.

![Eight lanes with the parts of the table that each worker took, and one lane for the browser](docs/screenshots/en/04-timeline.png)

### Large plans

Plans with many steps can be moved, zoomed and folded.

![Plan with five equal branches, each with the same join as its slowest step](docs/screenshots/en/05-large.png)

### Little memory

A native run with a limit of 1 MB. The plan shows which parts of a join went to disk.

![Sixteen parts of a join, nine of them written to disk, and the memory below the limit](docs/screenshots/en/06-memory.png)

### Loading a CSV file

Nothing is loaded before you decide what happens to the rows that do not fit.

![Four rows of a CSV file that do not fit, each with its line, the reason and the expected type](docs/screenshots/en/07-csv.png)

### Errors

![Message that there is no column instrment, with its place in the query and a button that uses instrument](docs/screenshots/en/08-error.png)

### On a small screen

<p>
<img src="docs/screenshots/en/09-phone-studio.png" alt="Studio at the width of a phone: query and result" width="270">
<img src="docs/screenshots/en/10-phone-why.png" alt="Why this plan at the width of a phone: the join orders" width="270">
<img src="docs/screenshots/en/11-phone-timeline.png" alt="Timeline at the width of a phone" width="270">
</p>

## The command line

A real session. Without `-c` the program is a shell, and with a file name the tables are kept in that file.

```console
$ quarry music.qry load requests.csv --type asked_on=DATE
separator: ,
first line: names
types from the first 4 records

column      type
----------  -------
request_id  INTEGER
asked_on    DATE
rating      VARCHAR

line 3, column asked_on: December has 31 days, expected DATE (the value is '2026-12-32')
conversion error: 1 of 4 rows do not fit, and nothing was loaded
hint: change a type with --type column=TYPE, or leave these rows out with --skip-bad

$ quarry --sample -c "SELECT s.region, count(*) AS plays, round(avg(p.seconds), 1) AS seconds
    FROM plays p JOIN stations s ON s.station_id = p.station_id
    WHERE s.region <> 'Coast' GROUP BY s.region ORDER BY plays DESC LIMIT 3"
region    plays  seconds
-------  ------  -------
Hills    120325    221.2
Valley   120067    221.4
Islands  120037    221.6
(3 rows)

$ quarry --sample -c "EXPLAIN SELECT k.instrument, count(*) AS plays FROM plays p
    JOIN tracks t ON t.track_id = p.track_id JOIN credits k ON k.track_id = t.track_id
    WHERE t.release_year = 2026 GROUP BY k.instrument ORDER BY plays DESC LIMIT 3"
plan                                                        estimated_rows
----------------------------------------------------------  --------------
limit 3                                                                  3
  sort by plays DESC, top 3                                              3
    project instrument, plays                                           14
      aggregate count(*) AS plays by instrument                         14
        inner join on track_id = t.track_id                          52663
          scan plays AS p: track_id                                 600000
          inner join on k.track_id = t.track_id                       2633
            scan credits AS k: k.track_id, instrument               120265
            project t.track_id                                         665
              filter release_year = 2026                               665
                scan tracks AS t: t.track_id, release_year           30000
(11 rows)
```

`EXPLAIN ANALYZE` runs the query and adds rows, time, workers, memory and skipped parts of each step. `EXPLAIN (ORDERS)` lists the join orders with the reason why each one lost. `EXPLAIN (ANALYZE, FORMAT JSON)` writes the file that the studio opens.

## Tech stack

| Component | Path | Stack |
|---|---|---|
| Engine | [`engine`](engine) | C++23, only the standard library |
| Command line | [`cli`](cli) | CLI11 |
| Browser build | [`wasm`](wasm) | Emscripten |
| Studio | [`studio`](studio) | TypeScript, React, Vite, Tailwind CSS, CodeMirror; the plan is drawn as SVG |
| Tests | [`tests`](tests), [`studio/e2e`](studio/e2e) | Catch2, libFuzzer, sanitizers, pytest with DuckDB, Vitest, Playwright, axe |
| Builds | [`scripts`](scripts), [`justfile`](justfile) | CMake, Ninja, vcpkg, just; MSVC on Windows, Clang on Linux |

All versions are pinned and listed in [docs/versions.md](docs/versions.md).

## Quick start

**Look at it.** [Open the studio](https://ayberkaarda.github.io/quarry/) and press *Run*.

**Use it.** Download the command line from the [releases](https://github.com/ayberkaarda/quarry/releases/latest). It runs on Windows 10 or later and on Linux with glibc 2.38 or later and `libgcc_s`, such as Ubuntu 24.04, both on x86-64. The files are not signed; `SHA256SUMS` has their checksums. Begin with the tables of the studio:

```sh
quarry --sample
```

**Build it.** Requirements: Python 3.12 or newer, Node.js 26.15.1, pnpm 12.30.1, [just](https://just.systems), and Visual Studio 2022 with the C++ tools on Windows, or Clang 23 with libc++ on Linux. `just setup` downloads everything else into `tools/`.

```sh
git clone https://github.com/ayberkaarda/quarry.git
cd quarry
just setup
just engine                      # build and test the engine and the command line
just browser                     # build and test the engine for the browser
pnpm --dir studio engine         # copy it to the studio
pnpm --dir studio dev            # start the studio on your computer
```

## Benchmarks

AMD Ryzen 5 7600 with 6 cores and 12 threads, 31 GB, Windows 11. Medians of at least five runs with a warm cache. The queries and tables are derived from TPC-H at scale factor 1; these are no official results.

| Target | Goal | Measured |
|---|---|---|
| Correct results | 22 of 22 like DuckDB | 22 of 22 at the scale factors 0.01, 0.1 and 1 |
| Time compared with DuckDB 2.0.1, geometric mean, 8 threads | at most 5 × | 2.97 × |
| Speed-up with 8 threads, scan and aggregation | at least 5 × | Q1: 5.56 ×, **Q6: 4.22 ×, missed** |
| Q9 and Q18 with 256 MB of memory | they finish | 117.1 and 98.9 ms |
| Loading CSV with 8 threads | at least 200 MB/s | 428 MB/s |
| Engine for the browser, compressed | at most 3 MB | 0.83 MB |
| First result in the browser after the engine is loaded | at most 1 s | 0.14 s on this computer; no laptop was tried |
| Large plan in the studio | 60 frames per second | 60, with 92 steps |
| Cancel | at most 100 ms | 3 to 26 ms in the browser, at most 32 ms natively without files; **not kept while files are written** |

DuckDB is faster in all 22 queries, with 8 threads between 1.28 times (Q22) and 8.16 times (Q17).

<details>
<summary>All queries, in milliseconds</summary>

| Query | Quarry, 8 threads | DuckDB, 8 threads | Ratio | Quarry, 1 thread | DuckDB, 1 thread | Ratio |
|---|---:|---:|---:|---:|---:|---:|
| Q01 | 109.4 | 20.9 | 5.24 | 607.9 | 85.5 | 7.11 |
| Q02 | 27.6 | 8.0 | 3.44 | 67.3 | 9.8 | 6.83 |
| Q03 | 47.2 | 15.7 | 3.00 | 193.5 | 45.4 | 4.26 |
| Q04 | 59.4 | 13.0 | 4.58 | 184.6 | 38.8 | 4.75 |
| Q05 | 57.3 | 17.2 | 3.33 | 215.7 | 53.2 | 4.05 |
| Q06 | 20.1 | 7.4 | 2.74 | 85.0 | 28.3 | 3.00 |
| Q07 | 45.9 | 16.7 | 2.75 | 192.0 | 50.6 | 3.80 |
| Q08 | 49.5 | 16.8 | 2.94 | 207.8 | 47.7 | 4.35 |
| Q09 | 101.3 | 44.7 | 2.26 | 356.0 | 145.5 | 2.45 |
| Q10 | 66.1 | 37.4 | 1.76 | 196.2 | 91.3 | 2.15 |
| Q11 | 17.0 | 7.0 | 2.42 | 40.9 | 15.0 | 2.73 |
| Q12 | 32.5 | 15.5 | 2.09 | 138.0 | 55.5 | 2.48 |
| Q13 | 93.3 | 44.1 | 2.11 | 398.9 | 137.9 | 2.89 |
| Q14 | 21.6 | 13.5 | 1.60 | 89.4 | 34.6 | 2.58 |
| Q15 | 52.0 | 9.3 | 5.56 | 172.8 | 31.4 | 5.50 |
| Q16 | 35.8 | 23.0 | 1.56 | 71.3 | 36.8 | 1.94 |
| Q17 | 116.4 | 14.3 | 8.16 | 262.5 | 51.3 | 5.12 |
| Q18 | 99.9 | 31.0 | 3.23 | 335.9 | 157.1 | 2.14 |
| Q19 | 43.8 | 17.8 | 2.46 | 159.2 | 46.6 | 3.42 |
| Q20 | 66.7 | 17.4 | 3.83 | 190.4 | 51.3 | 3.71 |
| Q21 | 208.6 | 29.2 | 7.14 | 640.4 | 107.8 | 5.94 |
| Q22 | 24.8 | 19.3 | 1.28 | 53.3 | 26.9 | 1.98 |

</details>

The search for a join order is worth it: with it the 22 queries take 0.60 of the time that they take in the order of their text (geometric mean, scale factor 1, one thread). None became slower by more than 5 %. Spreads, the scaling with 2 to 12 threads, the errors of the estimates and the method are in [docs/benchmarks](docs/benchmarks/README.md).

## Running tests

```sh
just check      # everything below that this system can run
just engine     # unit tests, SQL files and the command line
just browser    # the same unit tests as WebAssembly
just oracle     # comparison with DuckDB: 22 queries, random queries, little memory
just studio     # types, lint and unit tests of the studio
just e2e        # the studio in a real browser, headless, with the real engine
just sanitizers # address, undefined behaviour and threads, on Linux
```

The first `just oracle` downloads the data generator of DuckDB. After that the tests need no network. If port 4183 is taken, set `QUARRY_PORT` for `just e2e`.

## CI

- **windows, linux:** build with warnings as errors, unit tests, SQL files, command line; on Linux also format, static analysis, the direction of the includes, and the comparison with DuckDB.
- **sanitizers:** all tests with address and undefined behaviour checks and with the thread sanitizer, and two minutes of fuzzing for SQL, CSV and database files.
- **browser:** the engine as WebAssembly, the checks of the studio, and the browser tests with axe.
- **supply-chain:** secrets in the whole history, known vulnerabilities, risky settings.
- **pages:** puts the studio of the main branch on GitHub Pages.
- **release:** builds everything again for a version tag, tries the Linux program on systems with nothing installed, and makes a draft that a person publishes.

## Security notes

- **Queries, CSV files, database files and plan files are hostile input.** Their sizes and depths are limited, and the first three are fuzzed with address and undefined behaviour sanitizers on every pull request.
- **Nothing leaves the page.** The content security policy allows no other origin, and every browser test fails if a request goes to one.
- **Texts are never markup.** Tests put markup into queries, files and traces, and look for it in the page.
- **Temporary files** go to a private folder and are removed by the system when they are closed, also after a crash ([ADR-0008](docs/adr/0008-memory-and-files.md)).
- **A file is never half written.** A new one replaces the old one at the end, and damage is found by checksums ([the file](docs/internals/file-format.md)).

## Project status

| Phase | Scope | Status |
|---|---|---|
| 0 | Builds for three targets, CI, decisions | Done |
| 1 | Parser, binder, scan, filter, simple aggregates, CSV, command line | Done |
| 2 | Joins, grouping, sorting, subqueries | Done |
| 3 | File format, encodings, zone maps, statistics | Done |
| 4 | Optimiser with a log of its decisions | Done |
| 5 | Threads, memory budget, spilling to disk | Done |
| 6 | Studio in the browser | Done |
| 7 | Fuzzing, benchmarks against DuckDB, documentation, release | Done |

### Known limitations

- **Part of the SQL standard.** No window functions, `UNION` without `ALL`, `NATURAL` or `LATERAL` joins, recursive `WITH`, `ANY` or `ALL`. Subqueries that cannot become a join are refused with their place ([the list](docs/sql/README.md)).
- **Tables are written as a whole.** There is no `INSERT`, `UPDATE` or `DELETE`, and each change writes the complete file again. This is made for loading once and asking often.
- **One program at a time.** There are no transactions, and two programs should not write the same file.
- **A cancel can wait for the disk.** It takes less than 100 ms without files. A query that writes temporary files to a disk far behind took up to two seconds ([execution](docs/internals/execution.md#cancel)).
- **The browser uses one thread.** Threads there need headers that a static host cannot send. It also has at most 2 GB of memory and writes no temporary files.
- **Estimates know nothing about columns that depend on each other.** The first query of the studio shows this on purpose: new tracks are played more often than the statistics can tell.
- **Texts are only made smaller if they repeat.** Three quarters of the stored bytes of the test data are texts that no encoding helps ([storage](docs/benchmarks/storage.md)).
- **Not tried:** a real phone, a screen reader, a laptop slower than the test computer, macOS, and processors other than x86-64. The engine was also tried in Firefox and WebKit, the studio only in Chromium.

## Project structure

```text
quarry/
├── engine/        The engine: sql, bind, opt, exec, storage, api
├── cli/           The program `quarry`
├── wasm/          What the browser build exports
├── schema/        The plan as JSON
├── studio/        The studio, its browser tests and the script for the pictures
├── tests/
│   ├── unit/      Tests in C++, on all targets
│   ├── sql/       Queries with their results
│   ├── cli/       The command line
│   ├── fuzz/      Fuzz targets
│   └── oracle/    Comparison with DuckDB
├── bench/         What writes docs/benchmarks
├── scripts/       Tools, builds, the check of the include graph
└── docs/          SQL, internals, decisions, benchmarks
```

## Documentation

| Document | Contents |
|---|---|
| [docs/sql](docs/sql/README.md) | The SQL that works, its limits, and what differs from DuckDB on purpose |
| [docs/internals](docs/internals/README.md) | The way from the text of a query to its rows, as a guide through the code |
| [docs/internals/optimiser.md](docs/internals/optimiser.md) | Rules, estimates, costs and the search for a join order |
| [docs/internals/statistics.md](docs/internals/statistics.md) | What is known about a column, and how |
| [docs/internals/execution.md](docs/internals/execution.md) | Pipelines, workers, memory and temporary files |
| [docs/internals/file-format.md](docs/internals/file-format.md) | The `.qry` file byte by byte |
| [docs/internals/browser.md](docs/internals/browser.md) | The engine in the browser, how a query is cancelled there |
| [docs/benchmarks](docs/benchmarks/README.md) | All targets with their measured values, [against DuckDB](docs/benchmarks/execution.md), [the optimiser](docs/benchmarks/optimiser.md), [storage](docs/benchmarks/storage.md), [random queries and bytes](docs/benchmarks/fuzzing.md) |
| [docs/adr](docs/adr) | Decisions: [0001](docs/adr/0001-cpp23-without-dependencies.md) C++23 without dependencies, [0002](docs/adr/0002-vectorised-push-pipelines.md) vectors through pipelines, [0003](docs/adr/0003-own-file-format.md) own file format, [0004](docs/adr/0004-duckdb-as-the-oracle.md) DuckDB as the oracle, [0005](docs/adr/0005-one-engine-for-both.md) one engine for both, [0006](docs/adr/0006-layout-of-the-file.md) layout of the file, [0007](docs/adr/0007-morsels-and-order.md) morsels and order, [0008](docs/adr/0008-memory-and-files.md) memory and files, [0009](docs/adr/0009-cancel-in-the-browser.md) cancel in the browser |
| [docs/DECISIONS.md](docs/DECISIONS.md), [docs/BACKLOG.md](docs/BACKLOG.md) | Small decisions, and ideas outside the scope |
| [CHANGELOG.md](CHANGELOG.md) | What each version brings |

## License

Apache-2.0, see [LICENSE](LICENSE). [THIRD-PARTY.md](THIRD-PARTY.md) lists the works of others in the downloads, and the studio has theirs behind the link *Licences*.
