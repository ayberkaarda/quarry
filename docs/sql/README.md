# The SQL that works

The proof for each line here is in [tests/sql](../../tests/sql), and [tests/oracle](../../tests/oracle) compares
the results with DuckDB: the 22 queries that are derived from TPC-H, and random joins and subqueries.

## Statements

| | |
|---|---|
| `SELECT [DISTINCT] ... FROM table [AS name (columns)]` | also without `FROM` |
| `[INNER] JOIN`, `LEFT`, `RIGHT` and `FULL JOIN` with `ON` or `USING`, `CROSS JOIN`, `FROM a, b` | see below |
| `FROM (SELECT ...) AS name (columns)` | |
| `WITH name (columns) AS (SELECT ...), ...` | a table sees those before it; not `RECURSIVE` |
| `EXISTS (...)`, `x [NOT] IN (SELECT ...)`, `(SELECT ...)` as a value | see below |
| `WHERE`, `GROUP BY`, `HAVING` | `GROUP BY` takes expressions, positions and names from the `SELECT` list |
| `ORDER BY ... [ASC\|DESC] [NULLS FIRST\|LAST]` | nulls are last unless the query says something else |
| `LIMIT`, `OFFSET` | whole numbers |
| `UNION ALL` | the parts get common types |
| `CREATE TABLE name (column type, ...)`, `CREATE TABLE name AS SELECT ...` | |
| `DROP TABLE [IF EXISTS] name` | |
| `COPY table FROM 'file.csv' (HEADER, DELIMITER ',')` | all rows or none |
| `EXPLAIN SELECT ...` | the plan as text with the rows that each step is expected to give, without running it |
| `EXPLAIN ANALYZE SELECT ...` | runs the query and shows what each step has done instead of the rows, see below |
| `EXPLAIN (ORDERS) SELECT ...` | the orders of the joins that the engine looked at, and why it did not take them |
| `EXPLAIN (FORMAT JSON) SELECT ...`, `EXPLAIN (ANALYZE, FORMAT JSON) SELECT ...` | plan, decisions and measurements in one line, see below |

## Files

`quarry music.qry` opens the tables of a file, or begins a new one. `quarry music.qry load plays.csv` adds a table from a
CSV file, and `quarry music.qry -c "SELECT ..."` runs a query. The shell also knows

| | |
|---|---|
| `.save` | writes the changes again, if that has failed before |
| `.save FILE` | writes all tables to a new file and goes on with it; never over a file that exists |
| `.check` | reads everything and looks for damage |
| `.columns TABLE` | how each column is stored, and why |
| `.order ORDER`, `.order` | join in this order, as `EXPLAIN (ORDERS)` writes it, or let the engine decide again |

- Changes are written after each input: a `-c`, or what was typed until a semicolon at the end of a line. What worked
  before an error is written too. Nothing is written if nothing has changed.
- Every time the whole file is written under another name and then replaces the old one. If that fails, the old file is as
  it was, and the changes are still in memory.
- `COPY` into a table that is in the file reads all of its rows into memory first.
- Damage is an error of the queries that need the damaged part, and of no others. A file with a damaged part is not
  written again before the table is dropped.

[internals/file-format.md](../internals/file-format.md) describes the format.

`quarry --sample` begins with the tables of the studio: `stations`, `tracks`, `credits` and `plays`, with made-up data. So
`quarry --sample -c "EXPLAIN (ANALYZE, FORMAT JSON) SELECT ..." > plan.json` makes a plan that the studio can open next to its
own.

## Threads, memory and Ctrl+C

| Option | |
|---|---|
| `--threads 4` | threads that work on a statement; without it as many as the processor has |
| `--memory 256MB` | the most memory for the joins, aggregates and sorts of a query; without it there is no limit |
| `--spill-folder FOLDER` | where rows go that have no room in it; without it to the folder of the system for temporary files |

- No option changes the rows of a result or their order. Only a sum of `DOUBLE` can have other last digits.
- If even files do not help, the error names the step, the memory that it needs, and a limit that is enough with
  any number of threads.
- Tables in memory and the result are not part of the limit. [internals/execution.md](../internals/execution.md#memory) has
  the whole list.
- Ctrl+C stops the statement and not the shell. A table that was being loaded is not there then. Without a running
  statement Ctrl+C ends the program.
- Ctrl+C also stops a save. The file is as it was before then, and in the shell the next save writes all changes.

## `EXPLAIN ANALYZE`

One row for each step of the plan, the inputs below it:

| Column | |
|---|---|
| `estimated_rows` | what the engine expected |
| `rows`, `chunks` | what the step has given to the next one |
| `q_error` | the larger one of estimated / actual and actual / estimated rows, both at least 1. Rows that a `LIMIT` took away before a projection count as actual ones |
| `milliseconds` | time in this step, without the others; added up over all threads, so it can be more than the query took |
| `workers` | threads that worked on this step at the same time |
| `memory_bytes` | the most that the step kept at one time, for joins, aggregates and sorts |
| `spilled_bytes` | what it wrote to temporary files because of `--memory` |
| `partitions`, `spilled_partitions` | parts into which it divided its rows, and how many of them went to files |
| `groups_read`, `groups_skipped` | row groups of 122,880 rows. One is skipped if its zone maps show that no row can fit |
| `segments_read`, `segments_skipped` | columns of row groups that the query uses. One is also skipped if no row was left for which it was needed |
| `bytes_read` | size of these segments in the file |

The five about groups, segments and bytes read are `NULL` for all steps other than the scan of a table in a file. If a `LIMIT` is full, the rest is
neither read nor skipped. For a query on such a table, conditions right above the scan are computed together with it;
where the segment has a dictionary or runs, once for each different value.

`FORMAT JSON` has all of this, the syntax tree, and every decision of the optimiser: what each rule changed, with the
plan before and after it, where the estimates come from, and the orders of the joins. Each part names the places in the
query that it comes from. If a `LIMIT` had enough rows, `ending` says which steps it stopped, because their rows say
nothing about the estimate then. [schema/plan.schema.json](../../schema/plan.schema.json) describes it. `version` only
changes if an older reader could not use the document any more.

## Joins

- The engine chooses the order of the joins and which side it keeps in memory, from statistics.
  [internals/optimiser.md](../internals/optimiser.md) explains how. `EXPLAIN (ORDERS)` lists the orders, and `--order`,
  `.order` in the shell and `Connection::set_join_orders` ask for one of them.
- So a query without `ORDER BY` gives its rows in an order that can change with the data. `LIMIT` without `ORDER BY`, and
  `ORDER BY` with equal rows at the limit, may give other rows than the query as written would. The same query over
  the same tables always gives the same ones.
- Another order of the joins also adds the numbers of a `sum` or `avg` in another order. For whole numbers and
  decimals this changes nothing: the sum is exact, and it is an error only if the result itself is too large. A sum of
  `DOUBLE` is rounded after each row, so it can have other last digits, and much larger differences if large numbers
  cancel each other: `1e16 + 1 - 1e16` is 0, and `1e16 - 1e16 + 1` is 1. It never becomes infinite on the way, only if the
  total is above the largest `DOUBLE`.
- Comparisons with `=` between the two sides, in `ON` or in `WHERE`, are looked up in a hash table. Without one,
  every row meets every row.
- `USING (k)` gives one column `k`, which is the one of the left side, for a `RIGHT JOIN` of the right side, and
  for a `FULL JOIN` the one that is not null. `a.k` and `b.k` still work.
- `ON` sees the two sides of its join, and not the tables before a comma.
- `NATURAL` joins and `LATERAL` do not work.

## Subqueries

- A subquery can use the columns of the queries around it. It is not run for each row, but becomes a join.
- `x NOT IN (...)` is unknown, and so not true, if `x` or one of the values is null. `NOT EXISTS` has no such case.
- A subquery as a value gives `NULL` if it has no row, and an error if it has more than one. `count(*)` of no rows
  is 0, also in a correlated subquery.
- What cannot become a join is answered with "not supported" and the place of the column. This is a column of the
  query around
  - in a comparison other than `=` below an aggregate function, `GROUP BY` or `DISTINCT`, or in the aggregate
    function itself; `EXISTS` does not need its `DISTINCT` or `GROUP BY`, so there it works,
  - below `LIMIT`, inside of `UNION ALL`, or in the `ON` of an outer join,
  - in an `EXISTS`, an `IN` or a value inside of the subquery, which would be a query two levels further out,
  - on both sides at once in a subquery in the `ON` of an outer join.
- `= ANY (SELECT ...)`, `SOME` and `ALL` do not work. `IN`, `EXISTS` or a comparison with `min` or `max` can say the
  same, but look at nulls. Rows of several values, as in `(a, b) IN (SELECT ...)`, do not work either.

## Limits

One query has at most 64 tables and subqueries in its text, 250 if a table of `WITH` counts each time it is used,
and about 50 queries inside of each other.

## Types

`BOOLEAN`, `INTEGER` (32 bits), `BIGINT` (64 bits), `DECIMAL(digits, digits after the point)` with up to 38
digits, `DOUBLE`, `DATE`, `TIMESTAMP` with microseconds, `VARCHAR` in UTF-8. Years go from 1 to 9999.

- A text constant takes the type of the other side: `day < '2026-12-31'` compares dates. It is also rounded like
  that type, so `price = '1.234'` is true for a `DECIMAL(15,2)` of 1.23, as in DuckDB.
- A `CAST` that fails is an error only if a row needs its value. A text constant that takes the type of the other
  side is read before the query runs.
- Whole numbers and decimals are compared exactly, also if 38 digits are not enough for a type that holds both
  sides, as with a `DECIMAL(38,5)` and `0.000001`.
- `/` always gives a `DOUBLE`. `%` keeps the type and the sign of the left side.
- Sums and products of decimals grow. If both sides of a product have at most 18 digits, the result stays at 18,
  so that it fits in 64 bits. A result that does not fit is an error that shows the operator and both values.
- Rounding a decimal goes away from zero at a half. A `DOUBLE` that becomes a whole number goes to the even one.
- Texts are compared byte by byte. `NaN` equals itself and is above all other numbers.

## Operators and functions

`+ - * / %`, `= <> < <= > >=`, `AND OR NOT`, `IS [NOT] NULL`, `[NOT] BETWEEN`, `[NOT] IN (list)`,
`[NOT] LIKE`, `||`, `CASE`, `CAST(x AS type)`, `DATE '...'`, `TIMESTAMP '...'`, `date + number`,
`date - date`, `date + INTERVAL '3' MONTH`, `EXTRACT(YEAR FROM date)`

`abs`, `ceil`, `coalesce`, `day`, `floor`, `length`, `lower`, `mod`, `month`, `nullif`, `round`, `sqrt`,
`substring`, `trim`, `upper`, `year`

`count(*)`, and `count`, `sum`, `avg`, `min` and `max`, also with `DISTINCT`

## Different from DuckDB on purpose

| Here | DuckDB | Why |
|---|---|---|
| `sum` and `avg` can go above the range on the way to a result that fits | an error for decimals and infinity for `DOUBLE`, depending on the order of the rows | The order is chosen by the engine, so it must not decide between a result and an error. |
| `sum` of whole numbers and constants above 64 bits are `DECIMAL` | `HUGEINT` | There is no whole number above 64 bits. |
| Division by zero is an error, also for `DOUBLE` | infinity or `NaN` for `/`, and for `%` an error or, with a `DOUBLE`, `NaN` | A mistake should not hide in a result. `nullif(x, 0)` gives `NULL`. |
| `-2147483648` and `-CAST('-2147483648' AS INTEGER)` are of the type `INTEGER`, so the second one is an error | `BIGINT` for constants | A sign does not change a type. |
| Two decimals that would need more than 38 digits together, as in `coalesce`, keep all digits after the point. A number that is too large for that is an error | some digits after the point go away | Digits should not disappear without a word. |
| `year(NULL)` is a `BIGINT` | `DOUBLE` for a constant | The type is the same as for a column. |
| `CAST('1.5' AS INTEGER)` is an error | 2 | The text is no whole number. |
| `CAST('1e3' AS INTEGER)` and `CAST('1e3' AS DECIMAL)` are errors | 1000 | Only a `DOUBLE` is read with an exponent. |
| `CAST('1e400' AS DOUBLE)` is an error | infinity | The number does not fit. `'inf'` is read. |
| `CAST('2026-12-31 24:00:00' AS TIMESTAMP)` is an error | the next day | The last second of a day is 23:59:59. |
| Comparing a `DECIMAL(38,5)` with 33 digits before the point and `0.000001` works | an error in most cases, because the number is cast to `DECIMAL(38,6)` | The answer is known without the cast. |
| `floor` and `ceil` of whole numbers keep the type | `DOUBLE` | Nothing has to change, and large numbers stay exact. |
| `upper` and `lower` change the letters A to Z | all letters | The other letters need tables of Unicode. |
| A column that is only `NULL` is `INTEGER`, and `NULL \|\| 'a'` is `VARCHAR` | a type `NULL` | Every result has a type that a table can have. |
| Two tables of one `FROM` with the same name are an error | only if a column is used | The names of the result would not say where a column is from. |
| Mistakes in a `WITH` table are found if nobody uses it | they are not | A mistake is a mistake. |
| `x + (a / b)` can fail in a row where `x` is `NULL`, and so can the key of a join if the other side only has `NULL` | no error if `x` is `NULL` in all rows that are computed at once, or if no key can match | Which rows are computed together must not decide about an error. |
| `-2147483648 * 4294967296` fits in a `BIGINT`, and so do all products that do | on Windows, an error for some products at the end of the range | The result is right. |
| In `a JOIN b ON x AND y WHERE z`, conditions that can never fail come first, so `y` may not see a row with an error | it sees other rows, which can be more or fewer | [Which rows can cause an error](#which-rows-can-cause-an-error) says what holds. |
| `""` in a CSV file is an empty text | `NULL` without `allow_quoted_nulls false` | Otherwise a file could not say what it means. |
| `ON` cannot use a table before a comma | it can | The standard says so, and `CROSS JOIN` does it. |
| A name that two columns of a subquery in `FROM` have cannot be used | it is one of them | It could mean either. |
| Texts and whole numbers are never compared without `CAST` | the text is cast | The error is found before the query runs. |

## CSV files

`quarry load file.csv` shows the separator, whether the first line has names, and the types that it found in
the first 2,048 records. Each can be set: `--delimiter`, `--header`, `--no-header`, `--type price=DECIMAL(15,2)`.

- An empty field is `NULL`. Two quotes `""` are an empty text.
- Numbers with leading zeros, such as `007`, stay texts. So do numbers with an exponent or more than 38 digits
  if a `DOUBLE` cannot hold all of their digits.
- Every record is checked. The ones that do not fit are listed with their line and the reason, and nothing is
  loaded, unless `--skip-bad` leaves them out. Digits after the point are never rounded away from a `DECIMAL`.
- A type that was found holds for the whole file: a later `007`, ` 8 ` or `+1.5` in a column of numbers, or `1` in
  a column of `true` and `false`, does not fit either. `--type name=VARCHAR` keeps such values, and a type that is
  set with `--type` reads them as numbers and may round a `DOUBLE`.
- A quote that is never closed hides the rest of the file. That is always an error, also with `--skip-bad`.
- Blank lines are skipped and counted. In a file with one column they are `NULL`.

## Which rows can cause an error

An expression is computed for the rows that the query as it is written would look at, or for fewer. A condition
moves in front of others or below a join only if it can never fail. The division in
`WHERE a.k = b.k AND 10 / a.x > 1` only sees rows that have a partner. So a rule of the planner never adds an
error, but it can take away the rows that would have caused one.

Reading from a file changes nothing about this. A row group is only skipped because of a condition if none of the
conditions in front of it can fail, so a query has the same errors as over tables in memory.

Subqueries are the exception. A subquery, a table in `FROM` and a table of `WITH` are computed once and completely:

- An error inside of a subquery counts even if no row needs its value, as in
  `CASE WHEN false THEN (SELECT 1 / 0) END`, or if a condition of the subquery on the row around it would have
  left out the row with the error.
- More than one row in a subquery that is used as a value is an error as soon as a row reaches it, also if `CASE`,
  `AND` or `OR` would not have needed the value. Without any row it is no error.

### After the last row

`LIMIT` without `ORDER BY` stops early. Rows that it or `OFFSET` leaves out are not computed, so they cause no
error, also in the parts of a `UNION ALL`. Conditions and joins are the exception: if `WHERE`, `HAVING`, `ON` or a
subquery fails for a row that the result would not have needed, or a `sum` in it is too large, the query may stop
with that error or not. The rows that a query gives never depend on this.

### Several errors

If several rows would cause an error, a query gives the same one with any number of threads. With `--memory` it can be
another one of them, and so can the error for a result with too many rows.
