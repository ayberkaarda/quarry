# 0007: Workers take morsels, and the order of the rows stays the same

Status: accepted, 2026-12-26

## Context

[0002](0002-vectorised-push-pipelines.md) decided on pipelines whose source is cut into morsels. Open was how the
workers share the work, and what of a result may depend on their number. A `LIMIT` without `ORDER BY`, rows that
are equal in an `ORDER BY`, and which of several errors a query gives: all of this depends on the order of the rows
in a simple parallel engine. Then a query gives another answer each time, and no test can compare two runs.

## Decision

- Pipelines run one after the other. Each worker takes the next morsel from a counter, and pushes it through sinks
  of its own. The workers of a database are shared by all of its connections, and the thread that asks is one of
  them. So the same code runs with one worker where there are no threads.
- Morsels have numbers that go on through the whole query. A row has a place: the number of its morsel and its
  number in it. Every step that has to give rows in their order uses the place, and the others do not pay for it.
- The plan says from above where somebody sees the order: the result, a `LIMIT`, an `ORDER BY` with equal rows.
  Below an aggregate or on the build side of most joins nobody does.
- Groups that somebody sees come in the order of the hashes of their keys, which depends on nothing else.
- The error of the smallest morsel is the error of the query. It stops all later morsels, and earlier ones go on
  because they could have an earlier error.
- If the error comes from a step whose rows have no order, the query runs again with an order for all of them, only
  to find the first error.
- A `LIMIT` hands on the rows of the first unfinished morsel and lets other workers go ahead only a little.

So a query has the same rows in the same order, and the same error, with any number of threads.

## Alternatives

- Any order without `ORDER BY`, as the standard allows and other engines do. It is faster for a `LIMIT` over a
  filter that few rows pass. But the promise that a query gives the same answer twice is worth more here: the
  studio runs it again to show a plan, and the tests compare all rows between numbers of threads.
- A thread for each operator with queues between them: more moving of rows between caches, and as many threads as
  the plan has steps.
- Several pipelines of one query at the same time. It helps for joins of many small tables. The memory budget and
  the trace are easier to understand without it, and each pipeline already uses all workers.
- Saying that the error below an aggregate is any one of them. It costs nothing, but then a user who runs a query
  again sees another message, and has to guess whether something has changed.
- Coroutines or tasks that can be put aside. Waiting only happens in a `LIMIT`, and there for a short time.

## Consequences

- Joins that move rows to files have to sort their result if somebody sees its order. The memory for it counts as a
  second operator.
- A pipeline ends with its slowest morsel. So row groups of a file, with 122,880 rows, are cut into parts if a
  table has few of them.
- With a limit for the memory there is one exception, for errors only: see
  [execution.md](../internals/execution.md#errors).
