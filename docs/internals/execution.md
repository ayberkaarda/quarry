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
on, because they may have an error too, which then counts. Once a `LIMIT` is full, no later error counts, and neither
does a cancel. But conditions and joins below it look at a whole chunk before it gets the first row. If one of the rows in
that chunk has an error, the query fails, although the result may not have needed this row. So the size of a chunk
decides here. It is a constant, and only an option for tests changes it.

Below most aggregates rows have no order, so which error comes first there is a matter of luck. The same is true for the
keys of the right side of a join that only asks whether there is a partner. If a step without an order ends with an
error about the values of a row, the query runs once more. This time all steps keep the order, and the first error is
always the same one. A query that works pays nothing for this. One that fails takes longer than one that works: two to
four times as long in measurements, because keeping an order is work too, above all if rows go to files.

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
| buffers for reading files | the chunks on their way, up to 2,048 rows for each worker and step |
| groups on their way through an aggregate | the result, which has [a limit for its rows](../sql/README.md), and `CREATE TABLE AS` |
| | up to 64 chunks for each worker that waits in a `LIMIT` |
| | for each worker that writes a file a buffer of up to 64 KB |
| | for each worker without room up to 256 rows with 64 KB of texts, or one row, on their way to a file, and twice that when groups are put together |
| | 64 bytes for each block in a file |
| | plans, statistics, and what the library needs for each allocation |

A test replaces the allocator and compares what is counted with what the program really holds. For joins, aggregates
and sorts with 8 threads the difference is at most 1.2 MB. The system shows more: a scan of 4 million rows from a
file with 8 threads takes 54 MB alone, and the allocator keeps some of what it gets back. With `--memory 64MB` the
program had 114 MB for a sort, 138 MB for an aggregate and 134 MB for a join of this table, and with 2 MB about
30 MB each. With one thread and 2 MB it had 11 to 14 MB. A `LIMIT` over a join with 8 threads added up to 100 MB of
chunks that wait.

With a small limit fewer workers take part, one for each 128 KB of the promise.

### What has no room

The largest partition goes to a file, and so do the rows that come to it later. Every worker that writes has a file
of its own. Rows are written from where they are, without a copy of the block, so long texts need no memory for this.

- *Aggregates* read a partition back and put its groups together. If they have no room either, they are divided by
  the next bits of the hash.
- *Joins* write the left rows of such partitions to a file too, and join the pairs at the end. A pair without room
  is divided by the next 4 bits. If one of the parts still has 7/8 of the rows, most of them have the same key.
  Then the join takes as many right rows as have room, looks up all left rows, and goes on with the next right
  rows. If somebody sees the order, the pairs go through a sort.
- *Sorts* write sorted runs and merge them, in several rounds if the buffers for all of them have no room.

### Why a step always gets on

Workers do not see each other's open blocks. So a worker can find no memory although the others together have a lot
of it. These rules make sure that this is never the end of a query:

1. **While rows are collected nobody needs memory.** A worker asks the budget. If it gets nothing, the step moves its
   largest partition or run to a file. If there is none, the worker hands over its own open blocks, which can then be
   moved. If there is still no room, the rows go to a file at once, at most 256 of them at a time, through a small
   buffer that is not counted.
2. **Nobody waits for memory.** A worker only waits for others that are writing a partition at this moment. They need
   nothing for that but the disk, so there is no deadlock.
3. **Between two pipelines nobody has open blocks.** If a step then needs more than there is, all steps that still
   collect rows move them to files first.
4. **Afterwards a step needs little.** A sort needs two blocks to merge, and a join one block of each side and the
   table for it. A block has at most 256 KB, less if the promise is smaller, or one row. This does not depend on the
   number of threads. Aggregates divide a partition until it has room, and each time at least two rows of the same
   group become one, also if the memory has only room for one.
5. **So many workers read files again as have room for that**, and one of them always has.

What is left over is a limit that is too small for the rows themselves. For a query with *n* steps, (2*n* + 1) × (64 KB +
4 × what the step needs at once) is always enough, with any number of threads. The error says how much that is.
Below it one thread can be lucky where several are not, because the blocks are filled in another way. Two things grow
with the rows: a join keeps one byte for each left row of a partition whose right rows have no room together because
most of them have the same key, and a `FULL JOIN` with a visible order 8 bytes for each right row in memory.

If a step cannot go on, the error names the step, what it needs, what is left of the limit, and the limit that is
enough.

A result that is much larger than the limit takes its time. If somebody sees the order of a join with rows in files,
also a `LIMIT`, all pairs go through a sort. A test with 40 million pairs and 2 MB writes 12 GB, and takes 50 s
instead of 2.

### Files

They are in a folder with a random name inside of the folder of the system for temporary files, or inside of
`--spill-folder`. Only the user can open it. Each block has a checksum, which is compared after reading, and a full
disk is an error of the query like any other.

The system deletes a file when it is closed, so nothing stays after a success, an error, a cancel or a crash. Files
above 1 MB are closed by a thread of their own, a moment after the query, because the system may still be writing
them. Only the empty folder can be left, or files after a power cut. The next program that writes such files
removes them, but only from folders with a name of this kind that have a lock file which nobody holds.

The browser has no such files. A query that needs them ends with an error there, which names the step.

## Cancel

Ctrl+C or `CancelToken::cancel()` sets a flag. Every loop asks for it after at most a few thousand rows: scans,
both sides of a join and the pairs of one row, putting partitions together, sorting, merging, reading and writing
files, loading CSV files, statistics, the search for the order of joins and writing a `.qry` file. All workers have
stopped before the call returns, and the connection can be used again.

**Memory.** The system needs 0.1 to 1 ms to take back a megabyte. So a query that is cancelled or ends with an error
does not free what it holds, but gives it to a thread of the database that does nothing else. The same goes for the
columns of `CREATE TABLE AS` and for the text and the columns of a CSV file. The limit stays true:

- For the budget of the query the memory is still in use. Nobody gets it a second time.
- The next query with a join, an aggregate or a sort waits until everything is free that was given away before it,
  and so do `CREATE TABLE AS` and `COPY`. This wait can be cancelled too.
- The database waits for the thread when it is closed.

A query that works frees its memory itself, with all workers. If it is cancelled meanwhile, the rest goes to the
thread. The browser has no threads, so there everything is freed at once.

**Saving.** The new file has another name until it is complete, so a save can be stopped until just before it gets
the name of the old one. Then the old file is as it was, the new one is removed, and the changes stay in memory for
the next save. The new file goes to the disk in steps of 16 MB while it is written, because nobody can stop the system
while it does that. The Ctrl+C that stops a statement does not stop the save after it, because the statements before
it have worked. Another one does.

The tests count the questions instead of measuring time: a token says yes at the *n*-th question, and after it each
worker may only ask once more. `unit_tests "[clock]"` measures the time for each step with 8 threads and 6 million
rows, and for the large ones with 18 million. On the machine of [the benchmarks](../benchmarks/execution.md), without a
limit, the longest time until the query had stopped was:

| | 6 million rows | memory then | 18 million rows | memory then |
|---|---:|---:|---:|---:|
| join | 1 ms | 335 MB | 19 ms | 2,026 MB |
| full join | 4 ms | 402 MB | 32 ms | 2,163 MB |
| aggregate | 18 ms | 566 MB | 17 ms | 1,657 MB |
| sort | 16 ms | 553 MB | 12 ms | 1,880 MB |
| `CREATE TABLE AS` | 2 ms | 581 MB | 18 ms | 2,179 MB |

The memory is free up to a second later.

**The limit of 100 ms does not hold for a query that writes to files.** A write of up to 64 KB for each worker that has
begun cannot be stopped. It is over at once in nearly all cases. But when a disk is far behind, after tens of
gigabytes, Windows holds back every write, and single cancels took up to two seconds then. To be faster, the query
would have to return without its workers, and they would keep its memory and its files until their writes are over.
That is not worth it for a case that is so rare. The end of a save has the same problem, with up to 0.6 seconds. The
browser has no files, so it is not affected.

## The trace

With `EXPLAIN ANALYZE` each worker counts for itself, and the numbers are put together at the end. The time of a
step is the sum over all workers, so with 8 of them it can be 8 times the time on the clock. `EXPLAIN (ANALYZE,
FORMAT JSON)` also has every pipeline with its beginning and end, and what each worker did when. Neighbouring
morsels are drawn together if there are too many, so a plan never becomes large. [The
schema](../../schema/plan.schema.json) explains each number.

Without it, nothing is counted and no clock is read.

## What is slow

[The benchmarks](../benchmarks/execution.md) have been made with 6 cores and 12 threads. With 8 threads query 1
becomes 5.6 times faster, and query 6 only 4.2 times: the last two threads share the units of cores that are busy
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
