# 0008: A limit for the memory, and whole partitions in files

Status: accepted, 2026-12-26

## Context

Joins, aggregates and sorts keep rows until they have seen all of them. A large query must end with a result or
with an error, and neither take the memory of other programs nor be killed by the system.

## Decision

- There is one budget for a query. Joins, aggregates and sorts ask it before they take memory, and the answer is
  yes or no. Nobody waits for memory, so there is no deadlock.
- Each of these steps is promised a part of the limit: half of it is divided among them, and the other half goes to
  whoever comes first. So a step that begins late always has enough to move rows to a file.
- Rows lie in blocks with a fixed width and point to blocks with texts. Rows and their hashes stay as they are when
  they go to a file. Joins and aggregates divide them into partitions by bits of the hash, and move the largest
  partition first. Sorts move sorted runs.
- A partition that is still too large is divided again by the next bits, up to 56 bits. If nearly all rows stay
  together, they have the same key, and more bits do not help. Then a join takes as many right rows as have room
  and looks up all left rows in them, and so on with the next right rows. An aggregate never has this problem,
  because equal keys become one group.
- If even that has no room, the query ends with an error that names the step, what it needs and the limit.
- Files are in a folder of their own, which only this user can read. Each has a checksum for every block. The
  system removes them when they are closed, also after a crash, and what is left is removed by the next start if a
  lock shows that nobody uses it.

## Alternatives

- Letting the system swap: no code, and no control. The browser has nothing of the kind.
- One budget for each step. It wastes memory if one step needs little, and somebody has to choose the parts.
- A buffer manager with pages that can go to a file at any time. It is the better way if tables are larger than the
  memory, because it holds tables and rows of steps alike. Here tables in a file are read segment by segment, and
  only steps keep rows.
- Hybrid hash joins with dynamic sizes: the choice of the partitions that stay in memory is what this does already.

## Consequences

- The limit covers what steps keep, and not all memory of the program.
  [execution.md](../internals/execution.md#memory) lists what is outside.
- A result may have more rows than the memory has room for. That is a limit of its own, `max_result_rows`.
- In the browser there are no files. A query that reaches the limit ends with an error, and the tab goes on.
