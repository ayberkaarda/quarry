# Random queries and random bytes

Run on 2026-12-27 with quarry 1.0.0 on Windows, with 6 processes at once. `just fuzz 3600 1001` runs the same queries
again, as many as the time allows. A query is made from the seed and its number alone, so each of them can be looked at later.

## An hour of random queries

68,040 queries over random tables, each compared with DuckDB 2.0.1. The engine also answers each of them in other
ways, and all answers have to be the same: with 1 and 8 threads, with and without a memory limit, with and without the
rules of the optimiser. None of these queries found a mistake of the engine. Hours before this one did: see
[below](#what-it-found).

| | expressions of all types | joins and subqueries | joins of up to seven tables | little memory |
| --- | ---: | ---: | ---: | ---: |
| Queries | 41,460 | 17,280 | 8,220 | 1,080 |
| Same rows | 34,554 | 14,838 | 7,429 | 1,042 |
| Same rows, and an error if the rules do not take it away | 50 | | | |
| An error in both | 3,082 | 31 | 2 | |
| A year outside of 1 to 9999 | 3,217 | | | |
| Division by zero, which is infinity or NaN in DuckDB | 459 | 492 | 366 | |
| Division by zero in rows that nobody needs | | 13 | 3 | |
| An error only in the engine, beside a null | 56 | | | |
| An error only in DuckDB, in rows that a join leaves out | 28 | | | |
| An error only in DuckDB, for a product that fits | 2 | | | |
| Another type for a wide `DECIMAL` | 9 | | | |
| Another type for the year of a constant null | 3 | | | |
| A subquery with too many rows that only one of them needs | | 36 | 2 | |
| DuckDB gives another answer, or none, with its optimiser, and the same without it | | 3 | 1 | |
| Not supported by the engine, with an error that says so | | 1,867 | 417 | |
| More than 60,000 rows, so not compared | | | | 4 |
| Same rows, but several threads needed a larger limit than one | | | | 34 |

[docs/sql](../sql/README.md#different-from-duckdb-on-purpose) lists the differences that are there on purpose. The queries
that are not supported have a subquery that uses a column of the query around it below a `GROUP BY`, a `DISTINCT` or an
aggregate, and in another way than with a single `=`.

### How a difference is explained

No difference counts as one on purpose because of its kind alone. [reasons.py](../../tests/oracle/reasons.py) looks at
each query, and a difference without a reason is printed:

- **Errors.** The engine names the expression that failed. DuckDB computes that expression alone, and has to find the
  same: a value that is too large, a divisor that is zero, or a year out of range. This also holds if both have an
  error. An error with numbers is computed again: "7 + 1 does not fit" would be found.
- **An error beside a null.** The other side has to be null in all rows with the error.
- **An error only in DuckDB.** DuckDB runs the query again in steps, the join first. Then the error has to be gone and
  the rows have to be the same. For a product, it computes with more bits.
- **Another type.** The number of rows, all values and the order have to be the same, but for the digits that the shorter
  type does not have.
- **Joins and subqueries.** The part with the error runs alone. The conditions on the rows around a subquery are left out
  then, because the engine computes a subquery completely.

These checks are stricter than those of earlier runs, which accepted some differences by their kind.
[test_reasons.py](../../tests/oracle/test_reasons.py) gives them wrong results that they have to refuse.

The hour printed four queries, and in all of them the engine was right:

| Number | Why it was printed |
| --- | --- |
| 14005 | A group by a wide `DECIMAL`. DuckDB has one digit less, so two groups become one. With `CAST` to the same type it has the same 18 rows. This one was looked at by hand, and it is still printed. |
| 40002 | DuckDB computes the left side of `IN (SELECT ...)` for rows that the condition before it leaves out. |
| 9193, 14434 | Two divisions by zero that are there, but the check stopped at another error, or could not run its own query. |

The checks know the last three cases now, and the table counts them where they belong. All queries with joins were
classified again with these checks, and nothing else came out.

## What it found

| Found | Now |
| --- | --- |
| `round` of a `DOUBLE` that is just below a half, as 2.675, went up | It uses the exact value, as DuckDB does. |
| A join named a limit that is enough, and it was below the one that it had: the error counted the table of pointers without the rows | It counts everything that is needed at once. |
| Which of two errors is reported beside a value that is always null, the type of -2147483648, and the types of some wide `DECIMAL`s | These are differences on purpose, and they are in the list. |

These came up in earlier runs.

The random queries round to at most 3 digits, so they missed that `round` of a `DOUBLE` to more than 22 digits was often
wrong in its last digit. A review found it. Now 120,000 random values with 0 to 308 digits are what exact arithmetic gives.

### A run without an answer

One earlier hour ended after 26 minutes, because one run of the engine had no answer after 100 seconds. **The cause is
not proven.** What is known:

- The same query and all others of that hour have run again, several times, and none took too long. 5,563 more runs with
  the same options took at most 0.44 seconds each.
- The machine was overloaded then: 24 tests at once and a build, and this run had a low priority.
- Such a load is enough. With 12 busy programs on 4 of the hardware threads, runs with a low priority took 71 seconds
  in the middle, and one had no answer after 100 seconds. It finished 0.01 seconds after the others were stopped, so
  it had only waited for a processor.
- All waits in the code were read again, and no way was found in which two threads can wait for each other.

So it was most likely the load. If it was a rare mistake of the engine, it has not shown itself again.

## Random bytes

libFuzzer with the address and undefined behaviour sanitizers, on Linux, 45 minutes for each target:

| Target | What it does | Inputs | Problems |
| --- | --- | ---: | ---: |
| [sql](../../tests/fuzz/sql.cpp) | reads any text as SQL, prints it, reads it again, and plans the queries | 926,259 | 0 |
| [csv](../../tests/fuzz/csv.cpp) | loads any text as a CSV file | 125,720 | 0 |
| [table](../../tests/fuzz/table.cpp) | opens any bytes as a `.qry` file, with checksums made right | 3,955,004 | 0 |

The CI builds these targets and runs them for a short time on every pull request.
