# From a SQL string to the result

This is the text to begin with. It follows one query through the engine, says which file does what, and where the
details are. The tables are those of the studio and of `quarry --sample`: 600,000 plays of songs on 40 radio stations.
All output here is real, and [a test](../../tests/oracle/test_guide.py) runs the commands again and compares it.

```sql
SELECT s.region, count(*) AS plays, sum(p.listeners) AS listeners
FROM plays p
JOIN stations s ON s.station_id = p.station_id
WHERE p.played_on >= DATE '2026-06-01' AND p.seconds > 2 * 60
GROUP BY s.region
ORDER BY listeners DESC
LIMIT 3
```

`quarry --sample -c "SELECT ..."` answers:

<!-- output: -->
```text
region   plays   listeners
-------  -----  ----------
Islands  60560  1129277086
Hills    60649  1057874318
Plain    60336   973437798
(3 rows)
```

## The way in one picture

```text
text ──► tokens ──► syntax tree ──► plan as written ──► faster plan ──► pipelines ──► rows
     lexer      parser          binder              optimiser       executor     collect
     engine/sql                 engine/bind         engine/opt      engine/exec
```

Each folder may only use those to its left, and `engine/storage` and `engine/common`; `just layers` checks it. Everything
comes together in one place, [`engine/api/database.cpp`](../../engine/api/database.cpp): `Connection::run` parses the text,
`Runner::plan_of` binds and optimises, and `Runner::run_plan` executes. These three functions are a good first thing to
read. The command line ([`cli/main.cpp`](../../cli/main.cpp)) and the browser ([`wasm/`](../../wasm)) are two thin users of
the same class.

No function throws across a layer. Whatever can fail gives a `Result<T>`, which is a value or an `Error` with a code, a
message, a hint and the place in the query ([`engine/common/error.hpp`](../../engine/common/error.hpp)). `QUARRY_TRY(name,
expression)` takes the value or returns the error to the caller.

## 1. Text to tokens to a tree

[`lexer.cpp`](../../engine/sql/lexer.cpp) cuts the text into tokens, and [`parser.cpp`](../../engine/sql/parser.cpp) reads
them from left to right, with a function for each part of the grammar and a table of priorities for the operators.
The result is the tree in [`ast.hpp`](../../engine/sql/ast.hpp). It knows words only: nobody has looked whether there is a
table `plays`.

Each part of the tree keeps the bytes of the query that it was read from. These places go through all later steps, so
an error, a decision of the optimiser and a step in the studio can all point into the text. The tree of `p.seconds > 2 * 60`,
from `EXPLAIN (FORMAT JSON)`:

<!-- syntax: > -->
```text
operator >
  column p.seconds
  operator *
    number 2
    number 60
```

A query can come from anybody, so the depth of the tree and the length of the text have limits
([`token.hpp`](../../engine/sql/token.hpp), [`parser.cpp`](../../engine/sql/parser.cpp)), and a fuzz target feeds this
part with random bytes.

## 2. Names to columns: the plan as written

The binder ([`binder.cpp`](../../engine/bind/binder.cpp), [`scope.cpp`](../../engine/bind/scope.cpp)) looks up each name, gives
each column a number and each expression a type, and adds the casts that a comparison needs. This is where `p.sekonds`
becomes an error with a proposal. Subqueries become joins here ([`unnest.cpp`](../../engine/bind/unnest.cpp)), so no
later part knows what a subquery is.

It makes a tree of steps ([`plan.hpp`](../../engine/bind/plan.hpp)) that does just what the text says, in the order in which
SQL defines it: first the join, then `WHERE`, then the groups. With all rules of the optimiser switched off, `EXPLAIN`
shows it. Rows go from the bottom to the top:

<!-- output: --without fold-constants --without common-conditions --without move-conditions --without prune-columns --without join-order --without top-rows | EXPLAIN -->
```text
plan                                                                              estimated_rows
--------------------------------------------------------------------------------  --------------
limit 3                                                                                        3
  sort by listeners#2 DESC                                                                     5
    project region, plays, listeners#2                                                         5
      aggregate count(*) AS plays, sum(listeners) AS listeners#2 by region                     5
        filter (played_on >= DATE '2026-06-01') AND (seconds > (2 * 60))                  300223
          inner join if s.station_id = station_id                                         600000
            scan plays AS p: track_id, station_id, played_on, seconds, listeners          600000
            scan stations AS s: s.station_id, name, region                                    40
(8 rows)
```

`listeners#2` is the sum, because there is a column `listeners` too. Which rows an expression is computed for is part of
the meaning of a query, because it can fail; [the rules for that](../sql/README.md#which-rows-can-cause-an-error) bind
the optimiser.

## 3. A faster plan with the same result

The optimiser ([`optimiser.cpp`](../../engine/opt/optimiser.cpp)) applies six rules, one after the other:

<!-- output: | EXPLAIN -->
```text
plan                                                                        estimated_rows
--------------------------------------------------------------------------  --------------
limit 3                                                                                  3
  sort by listeners#2 DESC, top 3                                                        3
    project region, plays, listeners#2                                                   5
      aggregate count(*) AS plays, sum(listeners) AS listeners#2 by region               5
        inner join on station_id = s.station_id                                     303199
          filter (played_on >= DATE '2026-06-01') AND (seconds > 120)               303199
            scan plays AS p: station_id, played_on, seconds, listeners              600000
          scan stations AS s: s.station_id, region                                      40
(8 rows)
```

What has changed, as the decision log says it:

<!-- decisions -->
```text
fold-constants: seconds > (2 * 60) became seconds > 120
move-conditions: s.station_id = station_id is a key in the inner join of p and s
move-conditions: played_on >= DATE '2026-06-01' went from above the inner join of p and s to above the scan of p
move-conditions: seconds > 120 went from above the inner join of p and s to above the scan of p
prune-columns: The scan of p reads 4 of 5 columns
prune-columns: The scan of s reads 2 of 3 columns
top-rows: The sort keeps the first 3 rows and not all
```

With two tables there is only one order of the joins to choose, and the small table is on the right already, where the
hash table is made. With more tables, [`join_order.cpp`](../../engine/opt/join_order.cpp) compares the orders with a model of
their cost. It needs to know how many rows each step will give:
[`estimate.cpp`](../../engine/opt/estimate.cpp) computes that from [statistics](statistics.md) which are collected when a table is
loaded. [optimiser.md](optimiser.md) explains the rules, the estimates and the costs.

## 4. Steps to pipelines

The executor ([`execute.cpp`](../../engine/exec/execute.cpp)) goes through the plan once and builds chains of *stages*, from
the result down to the scans. A chain has to end where a step needs all rows before it can go on: the right side of
a join, an aggregate, a sort. So this plan becomes five pipelines that run one after the other:

<!-- pipelines -->
```text
1. scan stations → inner join                        1 morsel
2. inner join                                        64 morsels
3. scan plays → filter → inner join → aggregate      10 morsels
4. aggregate → project → sort                        64 morsels
5. sort → limit                                      1 morsel
```

The first writes the 40 stations into the partitions of a hash table, and the second makes the table of each partition. The
third does nearly all of the work. The fourth puts together the groups that the workers have found, and the
fifth gives the sorted rows to the result.

A pipeline cuts its source into *morsels*. Every worker thread takes the next morsel that nobody has
([`pipeline.cpp`](../../engine/exec/pipeline.cpp), [`workers.cpp`](../../engine/common/workers.cpp)), and pushes its rows through the
chain. 600,000 plays are 10 morsels of at most 65,536 rows.

## 5. Chunks through the steps

Rows move in chunks of up to 2,048, a column at a time. A `DataChunk`
([`vector.hpp`](../../engine/common/vector.hpp)) has a `Vector` for each column and a selection: the numbers of the rows that
still count. For one chunk of `plays`, the third pipeline does this:

1. The *scan* points at 2,048 values of each of the four columns. It copies nothing.
2. The *filter* ([`evaluate.cpp`](../../engine/exec/evaluate.cpp)) compares all days with a constant in one loop, then the seconds
   of the rows that are left, and makes the selection shorter. The columns stay as they are.
3. The *join* ([`join.cpp`](../../engine/exec/join.cpp)) computes the hashes of all `station_id`, looks them up together, and
   adds the region of the partner as a column.
4. The *aggregate* ([`group_by.cpp`](../../engine/exec/group_by.cpp)) looks up the group of each row in a table that only this
   worker has, and adds to `count(*)` and `sum(listeners)`.

`EXPLAIN ANALYZE` measures each step. Some of its columns, with four threads:

<!-- steps -->
```text
step                                                                          rows  estimated_rows
--------------------------------------------------------------------------  ------  --------------
limit 3                                                                          3               3
  sort by listeners#2 DESC, top 3                                                3               3
    project region, plays, listeners#2                                           5               5
      aggregate count(*) AS plays, sum(listeners) AS listeners#2 by region       5               5
        inner join on station_id = s.station_id                             303114          303199
          filter (played_on >= DATE '2026-06-01') AND (seconds > 120)       303114          303199
            scan plays AS p: station_id, played_on, seconds, listeners      600000          600000
          scan stations AS s: s.station_id, region                              40              40
```

The rows come out in the same order with any number of threads, and a query with an error gives the same error.
[execution.md](execution.md) explains how, and what happens if there is not enough memory: joins, aggregates and sorts write
partitions to temporary files ([`memory.cpp`](../../engine/exec/memory.cpp),
[`spill_rows.hpp`](../../engine/exec/spill_rows.hpp)) and read them again one by one.

## 6. The result

The last stage collects the rows ([`collect.cpp`](../../engine/exec/collect.cpp)), and `QueryResult` hands them out in chunks. The
command line writes them as a table, CSV or JSON ([`output.cpp`](../../cli/output.cpp)).

With `EXPLAIN (ANALYZE, FORMAT JSON)`, [`plan_json.cpp`](../../engine/api/plan_json.cpp) writes all that you have read here
into one document: the syntax tree, the decisions, the steps and the times.
[A schema](../../schema/plan.schema.json) describes it, and it is the only thing the studio needs to draw a query.

## If the tables are in a file

The scan is then [`file_scan.cpp`](../../engine/exec/file_scan.cpp). It asks for each row group of 122,880 rows whether the
smallest and largest values say that no row can fit ([`zones.cpp`](../../engine/exec/zones.cpp)), reads only the columns that
the query uses, and computes conditions on a dictionary once for each different value.
[file-format.md](file-format.md) describes every byte.

## What to read next

| To find out | Read |
|---|---|
| how threads, order, errors, memory and cancelling work together | [execution.md](execution.md) |
| how the best order of the joins is found, and when it is wrong | [optimiser.md](optimiser.md), [statistics.md](statistics.md) |
| what is in a `.qry` file, and how it is replaced without losing it | [file-format.md](file-format.md) |
| how the same engine runs in a page | [browser.md](browser.md) |
| which SQL works, and what is different from DuckDB on purpose | [sql/README.md](../sql/README.md) |
| why it is built like this and not in another way | [adr](../adr), [DECISIONS.md](../DECISIONS.md) |
| how fast it is, and where it misses its targets | [benchmarks](../benchmarks/README.md) |

To see it happen, set a breakpoint in `Connection::run`, or open the studio, run the query and go through its steps. To
change something, begin with the tests that show it: [`tests/sql`](../../tests/sql) has queries and their results as text,
[`tests/unit`](../../tests/unit) tests the parts, and [`tests/oracle`](../../tests/oracle) compares with DuckDB.
