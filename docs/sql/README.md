# The SQL that works

A query reads one table. Joins, subqueries, `WITH` and `EXPLAIN` are read by the parser but answered with
"not supported yet". The proof for each line here is in [tests/sql](../../tests/sql), and
[tests/oracle](../../tests/oracle) compares the results with DuckDB.

## Statements

| | |
|---|---|
| `SELECT [DISTINCT] ... FROM table [AS name (columns)]` | also without `FROM` |
| `WHERE`, `GROUP BY`, `HAVING` | `GROUP BY` takes expressions, positions and names from the `SELECT` list |
| `ORDER BY ... [ASC\|DESC] [NULLS FIRST\|LAST]` | nulls are last unless the query says something else |
| `LIMIT`, `OFFSET` | whole numbers |
| `UNION ALL` | the parts get common types |
| `CREATE TABLE name (column type, ...)`, `CREATE TABLE name AS SELECT ...` | |
| `DROP TABLE [IF EXISTS] name` | |
| `COPY table FROM 'file.csv' (HEADER, DELIMITER ',')` | all rows or none |

## Types

`BOOLEAN`, `INTEGER` (32 bits), `BIGINT` (64 bits), `DECIMAL(digits, digits after the point)` with up to 38
digits, `DOUBLE`, `DATE`, `TIMESTAMP` with microseconds, `VARCHAR` in UTF-8. Years go from 1 to 9999.

- A text constant takes the type of the other side: `day < '2026-12-31'` compares dates. It is also rounded like
  that type, so `price = '1.234'` is true for a `DECIMAL(15,2)` of 1.23, as in DuckDB.
- A `CAST` that fails is an error only if a row needs its value. A text constant that takes the type of the other
  side is read before the query runs.
- `/` always gives a `DOUBLE`. `%` keeps the type and the sign of the left side.
- Sums and products of decimals grow. If both sides have at most 18 digits, the result stays at 18, so that it
  fits in 64 bits. A result that does not fit is an error that shows the operator and both values.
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
| `sum` of whole numbers and constants above 64 bits are `DECIMAL` | `HUGEINT` | There is no whole number above 64 bits. |
| Division by zero is an error, also for `DOUBLE` | infinity or `NaN` | A mistake should not hide in a result. `nullif(x, 0)` gives `NULL`. |
| `CAST('1.5' AS INTEGER)` is an error | 2 | The text is no whole number. |
| `CAST('1e3' AS INTEGER)` and `CAST('1e3' AS DECIMAL)` are errors | 1000 | Only a `DOUBLE` is read with an exponent. |
| `CAST('1e400' AS DOUBLE)` is an error | infinity | The number does not fit. `'inf'` is read. |
| `CAST('2026-12-31 24:00:00' AS TIMESTAMP)` is an error | the next day | The last second of a day is 23:59:59. |
| `floor` and `ceil` of whole numbers keep the type | `DOUBLE` | Nothing has to change, and large numbers stay exact. |
| `upper` and `lower` change the letters A to Z | all letters | The other letters need tables of Unicode. |
| A column that is only `NULL` is `INTEGER`, and `NULL \|\| 'a'` is `VARCHAR` | a type `NULL` | Every result has a type that a table can have. |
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

## An error after the last row

`LIMIT` without `ORDER BY` stops early. Rows that it or `OFFSET` leaves out are not computed, so they cause no
error, also in the parts of a `UNION ALL`. Conditions are the exception: if `WHERE` or `HAVING` fails for a row
that the result would not have needed, the query may stop with that error or not. The rows that a query gives
never depend on this.
