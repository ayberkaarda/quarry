# Measured against the targets

Written by `just bench-targets` and not by hand. The queries are derived from TPC-H, and these are no official
results and not comparable to published ones. A time is the median of 5 runs after one that warms the cache, with
the fastest and the slowest one behind it.

AMD Ryzen 5 7600 6-Core Processor with 12 threads, 31 GB, Windows 11. quarry 1.0.0, built by MSVC 14.44 with /O2,
DuckDB 2.0.1, 2026-12-28. Other programs used at most 15 % of the processor before and after each of the 2
measurements, with a median of 12 %. 0 with more than that were made again.

|  | Target | Measured | Reached |
| --- | --- | --- | --- |
| Correctness | 22 of 22 queries equal to DuckDB at scale 0.01, 0.1 and 1 | 22, 22, 22 | yes |
| Speed | at most 5 times the time of DuckDB at scale 1, as a geometric mean | 2.97 on 8 threads, 3.50 on one | yes |
| Scaling | q01 at least 5 times faster with 8 threads | 5.56 | yes |
| Scaling | q06 at least 5 times faster with 8 threads | 4.22 | **no** |
| Memory | q09 finishes at scale 1 with 256MB | 117.1 (108.5 - 119.1) ms | yes |
| Memory | q18 finishes at scale 1 with 256MB | 98.9 (98.0 - 108.8) ms | yes |
| Estimates | the median q-error for each level of joins, without a target | 1.02, 1.08, 1.23, 1.08, 1.08, 230.53, 460.00 | published |
| Load | a CSV file at 200 MB/s or more on 8 threads | 428 (422 - 440) MB/s | yes |
| Browser | engine of at most 3 MB, compressed | 0.83 MB | yes |
| Browser | first query within 1 s after loading | 142 (140 - 144) ms | yes |
| Studio | a plan with 60 steps moves and zooms at 60 frames per second | 60.0 (60.0 - 60.0) | yes |

*Correctness* compares all rows and types, with one thread, with 8, and with 8 and 256MB of memory, over tables in
a file. *Scaling* looks at the two queries that read one table and put its rows into groups or a sum. This
processor has 6 cores, so 8 threads share them. The levels of *Estimates* go from joins of two tables to those with
six other joins below them. The *Browser* is headless Chromium on this machine, which is no laptop. The sizes are
those of `gzip -9`. The plan of the *Studio* has 92 steps, and the browser draws at most 60 frames per second.

One more target is not measured by this command: a cancel within 100 ms. It is **not kept while a query writes to
files**, see [how a cancel works](../internals/execution.md#cancel).

## Pages

|  |  |
| --- | --- |
| [execution.md](execution.md) | each of the 22 queries against DuckDB, 1 to 12 threads, little memory, CSV files |
| [optimiser.md](optimiser.md) | what the order of the joins is worth, all estimates, and the time of the optimiser |
| [storage.md](storage.md) | how small each column becomes, and how much a query does not have to read |
| [fuzzing.md](fuzzing.md) | an hour of random queries compared with DuckDB, and random bytes |
| [browser.md](../internals/browser.md) | the engine in three browsers |

Run it again with `just bench-execution`, `just bench-optimiser`, `just bench-storage` and then `just
bench-targets`, and with nothing else running.
