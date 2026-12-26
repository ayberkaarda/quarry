# The optimiser

It takes the plan that the query describes, step by step as written, and makes a faster one with the same result. It
also writes down what it did and why: `EXPLAIN (FORMAT JSON)` gives the whole log, and [the
schema](../../schema/plan.schema.json) explains each part. The code is in [engine/opt](../../engine/opt), and
[benchmarks/optimiser.md](../benchmarks/optimiser.md) shows what it is worth and where it is wrong.

## Rules

They run once, in this order. `--without NAME` switches one off, and the log has the plan before and after each rule
that changed something.

| Name | |
|---|---|
| `fold-constants` | Computes what is the same for all rows, and drops conditions that are always true. If a part fails, as in `1 / 0`, it stays, because perhaps no row reaches it. |
| `common-conditions` | `(a AND b) OR (a AND c)` becomes `a AND (b OR c)`, so that `a` can move or become a key. |
| `move-conditions` | Filters go down to the tables, and equalities become keys of joins. |
| `prune-columns` | A step only gets the columns that somebody above it uses. |
| `join-order` | Puts joins in the cheapest order and chooses the side of the hash table. |
| `top-rows` | A sort below a `LIMIT` only keeps the best rows. |

No rule makes a query fail that would not fail as written. A condition that can fail for some value of its types stays
behind everything that filters rows for it. A rule can take away the rows that would have caused an error.

## Estimates

[Statistics](statistics.md) of a column are its nulls, the number of different values *d*, a histogram and the most
common values. An estimate is never below one row.

| Condition | Share of the rows | Basis in the log |
|---|---|---|
| `x = constant` | the counted share if the value is a common one, otherwise what the common ones leave, divided by the other values; nothing outside of the smallest and largest value | common values, distinct values |
| `x < constant`, `BETWEEN` | position in the histogram; all ranges of one column are put together first | histogram |
| `x IN (...)` | sum of the equalities | as above |
| `x IS NULL` | nulls | counted |
| `x = y` in one table | 1 / max(*d*) | distinct values |
| `x < y` | both histograms against each other | histogram |
| `LIKE`, functions and everything else with one column | the condition is computed for the common values and for the bounds of the histogram, as if they were a sample | sample |
| `NOT`, `AND`, `OR` | as if the parts had nothing to do with each other, with three values for nulls | the worst of the parts |
| `sum(x) > constant` and other aggregates | a normal distribution from the mean and the variance of `x` and the rows per group | spread |
| anything else | 0.1 for `=`, 1/3 for the rest | guess |

**Joins.** For `a.x = b.y` the share of all pairs is 1 / max(*d*(x), *d*(y)), without the nulls. This says that all values
of the side with fewer ones have a partner. If `a.x = b.y` and `b.y = c.z`, the three are one group, and the share is the
same whichever two are compared first: the product of 1 / *d* over all members, times the smallest *d*. If two tables are
joined by several keys, their combinations are no more than the rows of a table. The smaller of the two numbers of
combinations counts, because most of the time these are foreign keys.

**Rows of the left side that find a partner**, for semi, anti, outer and mark joins: the values that the right side
still has, divided by the larger *d*. If a condition leaves *r* of *n* rows, a value with *n* / *d* rows is still there
with the probability 1 − (1 − *r* / *n*)^(*n* / *d*).

**Groups.** The product of all *d*, but for columns of one table no more than its rows, and then the formula above. Without
a known *d*: one group for ten rows.

**Without statistics** (`--statistics none`) only the number of rows of each table is known. Joins then assume
that the smaller table has each value once. `--statistics wrong` gives nonsense on purpose; tests use it to show that
results do not depend on estimates.

The estimates know nothing about columns that depend on each other, and nothing about a value that a subquery finds
at run time. Query 2 compares a cost with the smallest one of its part: the estimate is 1 row, and there are 44.

## Costs

The unit is a nanosecond of one thread. `just calibrate` measured the constants once, and they are checked in as
[cost_constants.hpp](../../engine/opt/cost_constants.hpp). So a plan depends on the tables and never on the machine.

| Step | Nanoseconds |
|---|---|
| scan | rows · (columns · `stored`), and nothing for a table in memory |
| filter, projection | rows · operators · `operation`. Neither copies anything: a filter only marks rows, and a column that a projection passes on is shared |
| hash join | build · (`build_row` + *k* + copy) + probe · (`probe_row` + *k*) + pairs · (`pair` + conditions) + rows · copy, with *k* = keys · `key` + `cache` · log₂(build / 4,096), and without the last part for a small table |
| aggregation | rows · (`group_row` + groups · `key` + calls · `call`) + result · `group` |
| sort | rows · (keys · log₂(rows) · `compare` + copy) |

A row of the hash table costs much more than one that looks into it. That alone puts the smaller side on the right,
and there is no other rule for it. "Copy" only counts columns that a later step needs.

`EXPLAIN` shows the predicted time of each step. It is good enough to compare plans, and not a promise.

## Which joins can change their order

A group of joins consists of **relations**. Inputs of inner joins are free. The right side of every other join is
*dependent*: it can be joined as soon as the relations that its condition uses are there, and always as the right side.

Why this never changes the result:

1. An inner join is a filter over all pairs. Filters can be applied in any order and early, if none of them can fail.
2. A semi, anti, mark, single or left join is a function of one row of its left side: the row stays or goes, gets a value,
   or is repeated with its partners. It looks at no other row. So it does not matter whether other tables were joined
   to this row before or after, as long as the columns that the function uses are there.
3. So the rows for a set of relations are the same bag for each order. For the optimiser this also means that the best
   plan of a set does not depend on how its parts were made, which is what dynamic programming needs.

What restricts it:

| | |
|---|---|
| `FULL JOIN` | rows without a partner on both sides depend on everything below it, so it only can exchange its two sides |
| a key or condition that can fail | it has to see the same pairs as in the query, so its join is treated the same way |
| a subquery as a value that could give more than one row | needs all relations that the query has on its left side, because the error must not appear for rows that the query would have lost |
| a relation that uses a column of an outer join | needs this join first |
| `LIMIT` without `ORDER BY` with something that can fail | the order stays as written. Other rows would come first, and one of them could fail. A `sum` counts only if its type is too small for so many rows, and an `avg` never |

A join without any condition makes all pairs. The search only looks at it if the query has parts that no condition links,
or if one side has at most one row. [optimiser_test.cpp](../../tests/unit/optimiser_test.cpp) compares the search with
all orders up to seven relations, and runs orders that it would never choose.

## Search

**Up to 12 relations** dynamic programming finds the cheapest order of all, including bushy ones: for each set of
relations, the cheapest way to make it from two smaller sets. **With more**, a greedy search joins the two parts that
give the fewest rows, again and again. If the order of the query is cheaper, it stays. The log names which one was used.

The log lists the 20 cheapest orders and the one of the query. For each it says which join makes it dearer.
`considered` is the number of orders there were; exchanging the sides of a join is not another order. If something costs
the same, the first one that was found stays, so the same query over the same table always has the same plan.

## Another order than the chosen one

```
quarry music.qry --order "((plays tracks) stations)" -c "EXPLAIN ANALYZE SELECT ..."
```

The text is what `EXPLAIN (ORDERS)` lists; the signs between the names can be left out. The right side of each pair is the
one in the hash table. `.order` does the same in the shell, and `Connection::set_join_orders` in the API. An order
belongs to the joins with exactly its tables. If two groups of a query have the same tables, the first order is for the
one that the log has first. An order that would change the result is an error, and so is an order together with
`--without join-order`.

## How it is tested

- All SQL files and the 22 queries without each rule and without all of them.
- The 22 queries with no and with wrong statistics, and with the dearest orders that the log lists.
- Random queries over three to seven tables against DuckDB, with all of this at random.
- The search against all orders, and every order against the plan as written.
- The 22 plans are files in [tests/oracle/plans](../../tests/oracle/plans). `just plans` writes them again, so a change of
  a plan is part of the commit that causes it.
- Random queries with a `LIMIT` below or above a step that fails for some rows, one row at a time, so that it matters which
  one comes first.
- The JSON of all of them against the schema. In each document the cost of the chosen orders is the sum of the joins of
  the plan, and a rule has changes exactly if the plan before it differs from the one after it. The fuzzer sends every query through all rules as well.
