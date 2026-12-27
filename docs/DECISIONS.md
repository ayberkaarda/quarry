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
| 2026-12-26 | Columns of a plan have numbers, and become positions right before the plan runs. | A rule can move a condition or a side of a join without changing any expression. |
| 2026-12-26 | Every subquery becomes a join, and one that cannot is an error. | Running it again for each row would be correct but slow, and a second way to run a query would have to be tested as well. |
| 2026-12-26 | Correlated conditions are moved up into the join. There is no general rule with a join of all outer values. | It covers `=` below aggregates and every condition elsewhere, which is all that the 22 queries need, and the plans stay readable. |
| 2026-12-26 | A table of `WITH` is planned again each time it is used. | Conditions can be moved into each copy. Keeping its rows is a choice for the optimiser with costs. |
| 2026-12-26 | Conditions only move if they cannot fail. The range of the types decides, so `a + b > 3` stays where it is for `INTEGER`. | No rule may cause an error that the query as written does not have. |
| 2026-12-26 | The rules of the planner can be switched off one by one, with `--without` in the command line. | Tests compare the results with and without them. |
| 2026-12-26 | A join gives its rows in the order of the left side, and then of the right side. | The result of `LIMIT` without `ORDER BY` does not depend on the size of a chunk. |
| 2026-12-26 | `NOT IN` without other conditions looks its value up in the hash table and remembers whether there was a null. | Comparing all pairs would take the product of both sizes. |
| 2026-12-26 | `ORDER BY` with `LIMIT` throws away the worst rows now and then instead of keeping a heap. The workers share the worst key that is still needed. | Most rows are left out by comparing eight bytes of a whole chunk. A heap would move rows one by one. |
| 2026-12-26 | The shell saves after each input, and the command line at the end. There is no `BEGIN` or `COMMIT`. | Nothing is lost if the program is closed, and a script with many statements in one input writes the file once. |
| 2026-12-26 | `quarry FILE` with a name that does not exist begins a new file, which appears with the first change. | It is how other tools of this kind work, and a wrong name leaves nothing behind. |
| 2026-12-26 | `.save FILE` never replaces a file. A file that somebody else has changed is not written either. | Losing data takes no confirmation here, so it must not happen by accident. |
| 2026-12-26 | A `.qry` file cannot be created by SQL. | `COPY ... TO` and `ATTACH` need rules of their own for names and types, and nothing needs them yet. |
| 2026-12-26 | Statistics are collected by every way to load rows, also for tables in memory. | The optimiser needs them in the browser too. It costs one more look at each value while loading. |
| 2026-12-26 | Conditions right above a scan of a file run inside of the scan. | It is the only place that knows the zone maps and the codes. `EXPLAIN ANALYZE` still shows both steps. |
| 2026-12-26 | Zone maps are used for comparisons with constants, `BETWEEN`, `IN` with up to 64 values, `IS NULL`, `AND`, `OR` and `NOT`, also through casts that keep the order. Not for `LIKE`. | This covers the conditions on dates and numbers, for which sorted tables are common. |
| 2026-12-26 | Fused multiplications are switched off for the compiler. | A sum of `DOUBLE` has the same digits on every processor. |
| 2026-12-26 | A number that does not fit into the common type of a comparison becomes the largest number in memory. | The other side always fits, so the answer is exact, and a hash join still has keys of one type. `BETWEEN`, `IN` and `CASE x` compare pair by pair then. |
| 2026-12-26 | Running out of memory is an error of the API and not an exception. | `std::bad_alloc` is caught where the API begins. The tests let every single allocation fail. |
| 2026-12-26 | A save is a success as soon as the file has its name, also if it cannot be opened again. | The data is stored. An error would make people save again or look for a loss that did not happen. |
| 2026-12-26 | Memory for texts keeps equal ones once if they are neighbours or have at least 64 bytes. | A file of a few KB must not need a GB. Looking up short texts would cost more than it saves. |
| 2026-12-26 | The order of the joins is searched with dynamic programming over all bushy trees, up to 12 relations. Above that a greedy search joins the parts with the fewest rows next. | The best order for the costs is certain, and 12 tables in a chain or a star take less than 10 ms. A clique of 12 takes 0.2 s. |
| 2026-12-26 | A left, semi, anti, single or mark join can move as soon as the tables that its condition uses are there. | It is a function of one row of its left side. A table of allowed exchanges would forbid some correct orders and is easy to get wrong. |
| 2026-12-26 | Joins with a condition that can fail, and full joins, only exchange their sides. Below a `LIMIT` without `ORDER BY` the order stays as written if anything can fail. | No order may cause an error that the query as written does not have. |
| 2026-12-26 | The constants of the costs are measured by a script and checked in. | A plan is the same on every machine, so a slow query can be looked at somewhere else, and the 22 plans can be files in the tests. |
| 2026-12-26 | There is no rule for the build side. The costs of a row in the hash table decide. | One reason less that the log would have to explain. |
| 2026-12-26 | Two keys between the same tables have as many combinations as the smaller table has rows. | Without it query 9 expects 36 rows and not 9,000, and 32,000 come out. Statistics for pairs of columns would know it, but have to be collected for the right pairs. |
| 2026-12-26 | The plan as JSON has a schema with a version, and the types of the studio are made from it. A test fails if they are old. | The studio must never guess what the engine meant. Forgetting to run a script is caught by CI. |
| 2026-12-26 | Snapshots of the 22 plans have the steps and not the estimates. | The last digit of an estimate depends on the mathematics library of the system. |
| 2026-12-26 | The decision log writes sentences and not codes. | A reason that a program puts together later could differ from what the optimiser did. |
| 2026-12-26 | A sum of 128 bits counts how often it wraps, and only the result has to fit. A sum of `DOUBLE` that would become infinite moves to a second one in units of 2^64. | The optimiser chooses the order of the rows, and threads will add up parts. Neither may decide whether a query fails. The normal case costs one comparison per row, which cannot be measured in query 1. |
| 2026-12-26 | The first workers of a `LIMIT` begin with few morsels, and more only if these were not enough. | `LIMIT 10` must not read the whole table on many threads. |
| 2026-12-26 | Groups come in the order of the hashes of their keys if somebody sees their order. | It does not depend on the threads, the memory or the size of a chunk, and costs less than remembering where each group was first. |
| 2026-12-26 | `-0.0` and `0.0` are one group, which is shown as `0.0`. | They are equal, and which of them came first would depend on the threads. |
| 2026-12-26 | CSV files are cut by counting quotes. Where a stray quote makes the count wrong, one worker reads the part again. | Nearly every file has quotes only where they belong. The result is always the one of reading from the beginning. |
| 2026-12-26 | With a small limit for the memory fewer workers take part, one for each 128 KB of the promise. | Many would only take the room away from each other, and write smaller blocks. |
| 2026-12-26 | Joins with rows in files sort their result if somebody sees its order. | Merging the parts in the order of the left rows would need all of them open at once. |
| 2026-12-26 | Files for rows take room on the disk in large steps, and a thread of its own closes the ones above 1 MB. | On Windows a file that grows with every write now and then stopped all writes for up to two seconds, and closing waits for the disk. Neither may delay a cancel. |
| 2026-12-26 | A worker lets its table of groups grow up to a million entries if most rows open a new group. | Query 17 takes half the time. A table that stays small finds few equal keys in rows without an order. |
| 2026-12-27 | A query that is given up leaves its memory to a thread that frees it, and the next query with a join, an aggregate or a sort waits for that. | The system took 112 ms for 570 MB, and more for more. A cancel may not take longer because a query is large, and the limit has to stay true. |
| 2026-12-27 | A save can be cancelled until just before the new file gets the name of the old one, but not by the Ctrl+C that stopped the statement before it. | Until then nothing has happened to the old file. The statements that have worked would be lost otherwise. |
| 2026-12-27 | A `.qry` file is stored on the disk in steps of 16 MB while it is written. | The system cannot be stopped while it stores a file. With one step at the end a cancel took up to six seconds, and the save is not slower. |
| 2026-12-27 | Rows that have no room while they are collected go to a file through a small buffer that is not counted. | A worker cannot know what others give back. With this it never has to, and a query that needs little never fails because of the threads. |
| 2026-12-27 | A query whose error comes from rows without an order runs again to find the first error. | The promise of the same error with any number of threads is kept, and only queries that fail pay for it. |
| 2026-12-27 | `--worker-memory` is an option for tests. | Without it a small limit means one worker, and the tests would never see many of them share little memory. |
| 2026-12-27 | The number of rows of a CSV file is estimated from its first rows and from samples of the whole text, and the smaller number counts. | Short rows at the beginning made it take 6.9 GB for a file that needs 0.8. |
| 2026-12-27 | In the browser the running engine asks a `blob:` address every 20 ms whether it was cancelled. | It needs no shared memory, which a static host cannot allow, and the tables stay. See ADR 0009. |
| 2026-12-27 | The browser build has the exceptions of WebAssembly. | A full memory becomes an error and no crash. The program is 0.83 MB with gzip, far below the limit of 3 MB. |
| 2026-12-27 | The engine in the browser gets at most 2 GB. | More needs unsigned addresses everywhere in JavaScript, and a tab with more is in danger on most computers. |
| 2026-12-27 | The sample is made by the engine itself, and `--sample` makes it natively. | Nothing has to be downloaded, and traces of the native engine fit the tables of the studio. |
| 2026-12-27 | Without files for rows that have no room, the error of a small limit says only that the step needs more than it can have. | Nobody knows how much would have been enough without running the query to its end. |
| 2026-12-27 | One cancel in the browser also ends the requests that wait, but not the short ones that read or tidy up. | The page asks for a plan and a run at once. A cancel between the two would have stopped only the plan. |
| 2026-12-27 | A script that fails in the studio says how many statements have worked, and which tables there are. | They are not taken back, as in the command line, so the page must not say that nothing has changed. |
| 2026-12-27 | The plan document says which steps a `LIMIT` has ended. It follows from the plan and from which steps had a worker. | A reader cannot know which side of a join is read completely, and the executor needs no code for it. |
| 2026-12-27 | `leftOut` in a plan document counts the rows that a `LIMIT` or `OFFSET` took away before a projection. | The `LIMIT` runs below the projection, so its few rows looked like a wrong estimate. |
| 2026-12-27 | `round` of a `DOUBLE` looks at its exact value, so `round(2.675, 2)` is 2.67 for a `DOUBLE`. A cast to `DECIMAL` does not. | DuckDB does both in the same way. The product with 100 is rounded to 267.5, which would become 2.68. |
| 2026-12-27 | The command line for Linux is linked with the C library of the system, which has to be glibc 2.38 or later, and with its `libgcc_s.so.1`. | A static glibc would bring the duties of the LGPL, and another C library another speed. Older systems can build it. |
| 2026-12-27 | A release is a draft that a person publishes. Its commit has to be on main with a green CI, and nothing in it comes from a cache. | A tag alone should not offer files to others, and another workflow must not change what is in them. |
| 2026-12-27 | The page has relative addresses, and the same build is for GitHub Pages and for the download. | It runs in a folder of any name, and the browser tests look at it below `/quarry/`. |
