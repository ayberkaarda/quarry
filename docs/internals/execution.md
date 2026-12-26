# How a query runs

The code is in [engine/exec](../../engine/exec). The decisions behind it are
[0002](../adr/0002-vectorised-push-pipelines.md), [0007](../adr/0007-morsels-and-order.md) and
[0008](../adr/0008-memory-and-files.md), and [benchmarks/execution.md](../benchmarks/execution.md) has the times.

## Pipelines and workers

A *pipeline* takes the rows of a source, pushes them through steps that need only the current chunk, and ends in a
step that has to see all rows: the right side of a join, an aggregate, a sort or the result. The pipelines of a
query run one after the other, and each uses all workers.

The source is cut into *morsels*: 65,536 rows of a table in memory, a row group of 122,880 rows in a file or a part
of one if the table has few of them, a partition of an aggregate, a range of sorted rows. A worker takes the next
number from an atomic counter and pushes the rows of that morsel through sinks that only it uses. Two workers meet
when they take a morsel, when they hand over many rows at once, when they ask for memory for a block, and when the
first of them reads a column of a row group. None of this happens for each chunk.

`--threads` or `Options` sets the number of workers, and without it there are as many as the processor has. The
connections of a database share them. The thread that asks for the query is one of them, so with one worker, as in
the browser, no other thread exists and the code is the same.

## The order of the rows

Rows come in the same order with any number of threads. This makes `LIMIT` without `ORDER BY` and equal rows in an
`ORDER BY` repeatable. The numbers of the morsels go on through the whole query, and

- the result puts the chunks together by the number of their morsel;
- a `LIMIT` hands on the rows of the first morsel that is not finished. The others keep at most 64 chunks and then
  wait. At first only a few of them begin, so that `LIMIT 10` does not read the whole table;
- a sort compares the place of rows that are equal: the number of the morsel and of the row in it;
- groups come in the order of the hashes of their keys, and groups with the same hash in the order of the keys;
- a join gives the rows of its left side in their order, and the partners of each in the order of the right side.
  The right rows without a partner of a `FULL JOIN` come last.

Nobody sees the order below most aggregates and sorts without equal rows. The plan is asked from above who needs
one, and only then places are kept.

## Errors

The error of the smallest morsel is the one that the query gives. It stops all later morsels, while earlier ones go
on, because they may have an error too, which then counts. What is behind the last row of a full `LIMIT` does not
count, and neither does a cancel after it.

The same query gives the same error with any number of threads. The exceptions:

- With a limit for the memory, a query that has several errors may give another of them than without. Rows in files
  are looked at later than the others.
- If a result has too many rows and also an error, it may be either.
- [Conditions and joins behind a `LIMIT`](../sql/README.md#after-the-last-row) may stop a query or not.

## Rows in memory

Joins, aggregates and sorts write rows one after the other, each with the same width, into blocks. A text is a
pointer into a block for texts. Before blocks go to a file, pointers become positions, and after reading they
become pointers again.

*Joins and aggregates* begin a row with the hash of its keys. The upper bits choose one of 64 partitions, or 16 if
the operator is promised less than 8 MB. The lower bits choose the place in a table of pointers, with 16 other bits
of the hash, a tag, in the upper part of each entry. So a key that is not there is nearly always found out without
looking at a row.

### Hash join

1. Workers write the rows of the right side into partitions.
2. For each partition one worker makes the table. Rows with the same key form a list in the order of the right
   side.
3. Workers look up the left rows, one chunk at a time: compute all hashes, prefetch the entries, compare the tags,
   prefetch the rows, compare the keys, compute the other conditions. Rows with an open answer go on with the next
   partner.
4. For a `FULL JOIN`, right rows that nobody has marked follow. The mark is an atomic flag in the row.

### Aggregates

Each worker has a small table of its own. If it is full, its groups go to the partitions, and it begins again. If
most rows open a new group, the table is allowed to grow, because a larger one finds more rows of the same group.
At the end each partition is put together by one worker. Everything that is kept for a group can be merged with
another part of the same group: sums are exact and count how often they have wrapped, so the order does not matter.
Only a sum of `DOUBLE` can have other last digits, because it is rounded after each row.

An aggregate with `DISTINCT` first makes groups by the keys and the value, and then aggregates these.

### Sort

Each row begins with a *normalised key*: bytes that have the right order when they are compared from the left. Only
texts longer than the key need another look. Workers sort runs of up to 65,536 rows. Then the runs are cut into
ranges with the same number of rows, and each range is merged by one worker.

With a `LIMIT`, each worker keeps only the best rows and throws the others away now and then. The worst row that
anybody still needs is shared, so that all workers can leave out most rows by looking at eight bytes.

## Memory

`--memory 256MB` is a limit for what joins, aggregates and sorts keep. They ask before they take, for a block at a
time, and get a yes or a no. Each of the *n* steps of a query is promised limit / (2*n* + 1), and the rest goes to
whoever asks first.

| Counted | Not counted |
|---|---|
| rows, texts, tables of pointers, entries of sorts | tables in memory, and the columns that a scan has just decoded |
| buffers for reading and writing files | the chunks on their way, up to 2,048 rows for each worker and step |
| groups on their way through an aggregate | the result, which has [a limit for its rows](../sql/README.md), and `CREATE TABLE AS` |
| | up to 64 chunks for each worker that waits in a `LIMIT` |
| | plans, statistics, and what the library needs for each allocation |

With a very small limit fewer workers take part, one for each 4 KB of the promise.

### What has no room

The largest partition goes to a file, and so do the rows that come to it later. Every worker that writes has a file
of its own.

- *Aggregates* read a partition back and put its groups together. If they have no room either, they are divided by
  the next bits of the hash.
- *Joins* write the left rows of such partitions to a file too, and join the pairs at the end. A pair without room
  is divided by the next 4 bits. If one of the parts still has 7/8 of the rows, most of them have the same key.
  Then the join takes as many right rows as have room, looks up all left rows, and goes on with the next right
  rows. If somebody sees the order, the pairs go through a sort.
- *Sorts* write sorted runs and merge them, in several rounds if the buffers for all of them have no room.

If a step cannot go on even so, the query ends with an error that names the step, what it needs and the limit.

### Files

They are in a folder with a random name inside of the folder of the system for temporary files, or inside of
`--spill-folder`. Only the user can open it. Each block has a checksum, which is compared after reading, and a full
disk is an error of the query like any other.

The system deletes a file when it is closed, so nothing stays after a success, an error, a cancel or a crash. Files
above 1 MB are closed by a thread of their own, a moment after the query, because the system may still be writing
them. Only the empty folder can be left, or files after a power cut. The next program that writes such files
removes them, but only from folders with a name of this kind that have a lock file which nobody holds.

The browser has no such files. A query that needs them ends with an error there.

## Cancel

Ctrl+C or `CancelToken::cancel()` sets a flag. Every loop asks for it after at most a few thousand rows: scans,
both sides of a join and the pairs of one row, putting partitions together, sorting, merging, reading and writing
files, loading CSV files, statistics and the search for the order of joins. All workers have stopped before the
call returns, and the connection can be used again. Writing a `.qry` file cannot be stopped, because half a file is
worth nothing.

The tests count the questions instead of measuring time: a token says yes at the *n*-th question, and after it each
worker may only ask once more. `unit_tests "[clock]"` measures the time for each step with 8 threads and 6 million
rows. On the machine of [the benchmarks](../benchmarks/execution.md) all of them stopped within 75 ms, with files
and without, but for one: 570 MB of groups took up to 112 ms, because the system needs that long to take back the
memory. So the time grows with the memory in use. A write also has to wait if the disk cannot take more.

## The trace

With `EXPLAIN ANALYZE` each worker counts for itself, and the numbers are put together at the end. The time of a
step is the sum over all workers, so with 8 of them it can be 8 times the time on the clock. `EXPLAIN (ANALYZE,
FORMAT JSON)` also has every pipeline with its beginning and end, and what each worker did when. Neighbouring
morsels are drawn together if there are too many, so a plan never becomes large. [The
schema](../../schema/plan.schema.json) explains each number.

Without it, nothing is counted and no clock is read.

## What is slow

[The benchmarks](../benchmarks/execution.md) have been made with 6 cores and 12 threads. With 8 threads query 1
becomes 5 times faster, and query 6 about 4.5 times: the last two threads share the units of cores that are busy
already. In the slowest queries compared with DuckDB, `EXPLAIN ANALYZE` shows

- query 17: every worker finds nearly all of the 200,000 groups, so 8 workers together keep 150 MB instead of 19
  MB, take three times as much time as one, and put the groups together afterwards;
- query 21: about 50 of its 215 ms are the time between two pipelines, when the system takes back hundreds of MB of
  the last join;
- query 15: the table of its `WITH` is used twice, and is computed twice;
- query 1: the sums and averages of decimals are computed exactly with 128 bits, one call after the other.

## Loading CSV files

A line can only be told from a line break inside of quotes if everything before it is known. So the workers first
count the quotes in parts of 1 MB, all at the same time. With the number of quotes before each part, the first line
that begins in it is known, and all workers read their parts at the same time.

A quote in the middle of a field without quotes is an ordinary character, and then the count is wrong. This shows:
the part before ends inside of a quote. That part is read again by one worker up to the end of a line, and from
there it goes on as before. Lines are counted within each part and added up afterwards, so messages name the right
one.
