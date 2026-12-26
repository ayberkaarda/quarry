# Decisions

Small decisions that are cheap to change. Larger ones are in [adr](adr).

| Date | Decision | Reason |
|---|---|---|
| 2026-12-26 | `std::flat_map` and `std::move_only_function` are not used. | The library of MSVC 14.44 lacks the first, libc++ 23 the second. `tests/unit/features_test.cpp` compiles what is used: `expected`, `mdspan`, `print`, `format`, explicit object parameters, `if consteval`, `views::enumerate`, `ranges::to`. |
| 2026-12-26 | Clang uses libc++ on Linux too. | It is the library of the browser build, so there are two standard libraries to support and not three. |
| 2026-12-26 | Catch2 is 3.16.0 instead of 3.16.1. | It is the version in the pinned package baseline. |
| 2026-12-26 | Types, vectors and errors are in `engine/common`. | Storage and execution both need them, and dependencies only point downwards. |
| 2026-12-26 | The build is started by a Python script. | It finds Visual Studio, downloads tools with checksums and is the same for a developer and CI. |
| 2026-12-26 | One unsigned number type with two words, and a signed one that refuses to overflow. | MSVC has no `__int128`, and decimals need sums of 38 digits. |
| 2026-12-26 | Expressions have at most 500 levels, parentheses 100, and one list of a query 4,096 entries. | Everything after the parser uses recursion, and the stack of a browser worker has 1 MB. |
| 2026-12-26 | A validity mask has one byte for each value, not one bit. | The kernels stay simple, and compilers can vectorise them. Files will store bits. |
| 2026-12-26 | Tables in memory never change. Adding rows makes a new table. | A running query needs no lock, and a result can point into the table instead of copying it. |
| 2026-12-26 | The binder writes every cast into the plan, and kernels only exist for equal types. | It keeps the number of kernels small, and a plan shows what is computed. |
| 2026-12-26 | `AND`, `CASE` and `COALESCE` compute later parts only for the rows that need them. | `x <> 0 AND 10 / x > 1` must not fail, whatever the size of a chunk is. |
| 2026-12-26 | `LIMIT` runs below the projection. | Otherwise an expression would be computed for rows after the last one, and an error there would depend on the size of a chunk. |
| 2026-12-26 | The class for a result is `QueryResult`. | `Result<T>` is the name for a value or an error. |
| 2026-12-26 | A result with more than 1,000,000 rows is stopped. `Options` can change it. | It protects the memory of a browser tab. `CREATE TABLE AS` has no such limit. |
| 2026-12-26 | The CSV loader takes `DECIMAL(18,s)` or `DECIMAL(38,s)` and not the exact number of digits of the sample. | 18 digits need as much memory as 3, and a later row with a larger number still fits. |
| 2026-12-26 | `COPY` loads all rows or none. Only `quarry load --skip-bad` leaves rows out. | Nothing is left out without being asked for. |
| 2026-12-26 | Results of `DOUBLE` are compared with DuckDB with a relative tolerance of 1e-12, everything else exactly. | The order of additions changes the last digits. |
