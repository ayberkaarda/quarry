# Random queries and random bytes

Run on 2026-12-27 with quarry 1.0.0 on Windows, with 6 processes at once. `just fuzz 3600 1001` runs the same queries
again, as many as the time allows. A query is made from the seed and its number alone, so each of them can be looked at later.

## An hour of random queries

23,520 queries over random tables, each compared with DuckDB 2.0.1. The engine also answers each of them in other
ways, and all answers have to be the same: with 1 and 8 threads, with and without a memory limit, with and without the
rules of the optimiser.

| | expressions of all types | joins and subqueries | joins of up to seven tables | little memory |
| --- | ---: | ---: | ---: | ---: |
| Queries | 15,360 | 4,500 | 2,820 | 840 |
| Same rows | 12,786 | 3,821 | 2,578 | 811 |
| An error in both | 1,172 | 6 | 2 | |
| A year above 9999 | 1,196 | | | |
| Division by zero, which is infinity or NaN in DuckDB | 173 | 144 | 113 | |
| An error only in the engine, beside a null | 15 | | | |
| An error only in DuckDB, in a join key | 12 | | | |
| Another type for a wide `DECIMAL` | 5 | | | |
| A subquery with too many rows that only one of them needs | | 11 | 1 | |
| DuckDB gives another answer without its optimiser, and that one is the same | 1 | | | |
| Not supported by the engine, with an error that says so | | 518 | 126 | |
| More than 60,000 rows, so not compared | | | | 4 |
| Same rows, but several threads needed a larger limit than one | | | | 24 |
| **A mistake of the engine** | 0 | 0 | 0 | **1** |

[docs/sql](../sql/README.md#different-from-duckdb-on-purpose) lists the differences that are there on purpose. The queries
that are not supported have a subquery that uses a column of the query around it below a `GROUP BY`, a `DISTINCT` or an
aggregate, and in another way than with a single `=`.

## What it found

| Found | Now |
| --- | --- |
| `round` of a `DOUBLE` that is just below a half, as 2.675, went up | It uses the exact value, as DuckDB does. |
| A join named a limit that is enough, and it was below the one that it had: the error counted the table of pointers without the rows | It counts everything that is needed at once. |
| Which of two errors is reported beside a value that is always null, the type of -2147483648, and the types of some wide `DECIMAL`s | These are differences on purpose, and they are in the list. |

The first and the last ones came up in runs before this hour, and the second one in the hour itself. Afterwards
the same query passes, and 1,320 more queries with little memory and seed 1002 found nothing.

An earlier hour with the same seed ended after 26 minutes, because one run of the engine had no answer after 100
seconds. The machine was overloaded then: 24 tests at once and a build, and this run had a low priority. The
hour above went through the same queries, and none of them took too long. 5,563 more runs with the same options took
at most 0.44 seconds each. So it was most likely the load, but that is not proven.

## Random bytes

libFuzzer with the address and undefined behaviour sanitizers, on Linux, 45 minutes for each target:

| Target | What it does | Inputs | Problems |
| --- | --- | ---: | ---: |
| [sql](../../tests/fuzz/sql.cpp) | reads any text as SQL, prints it, reads it again, and plans the queries | 926,259 | 0 |
| [csv](../../tests/fuzz/csv.cpp) | loads any text as a CSV file | 125,720 | 0 |
| [table](../../tests/fuzz/table.cpp) | opens any bytes as a `.qry` file, with checksums made right | 3,955,004 | 0 |

The CI builds these targets and runs them for a short time on every pull request.
