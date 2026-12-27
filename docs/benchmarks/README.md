# Measured against the targets

The numbers of version 1.0.0 are not measured yet. `just bench-targets` writes them into this page, next to each target
of the project. The pages about times and sizes are from the version that they name.

## Pages

|  |  |
| --- | --- |
| [execution.md](execution.md) | each of the 22 queries against DuckDB, 1 to 12 threads, little memory, CSV files |
| [optimiser.md](optimiser.md) | what the order of the joins is worth, all estimates, and the time of the optimiser |
| [storage.md](storage.md) | how small each column becomes, and how much a query does not have to read |
| [fuzzing.md](fuzzing.md) | an hour of random queries compared with DuckDB, and random bytes |
| [browser.md](../internals/browser.md) | the engine in three browsers |
