# Changes

Versions follow [Semantic Versioning](https://semver.org). The version of the `.qry` format and of the plan document
are counted on their own.

## 1.0.0

The first version.

**Engine**

- SQL with joins of all kinds, grouping, `HAVING`, `DISTINCT`, `WITH`, `UNION ALL`, `ORDER BY`, `LIMIT`, and subqueries
  that become joins. [docs/sql](docs/sql/README.md) lists what works, what does not, and what differs from DuckDB.
- Decimals with up to 38 digits, dates, timestamps and texts in UTF-8.
- An optimiser with six rules, statistics of each column and a cost model. It keeps the orders of the joins that it did not
  take, and says why.
- Vectorised execution on all threads. The number of threads never changes a result or its order, but for the last
  digits of a `sum` or `avg` of `DOUBLE`, which is rounded after each row. For errors there are
  [three exceptions](docs/internals/execution.md#errors): it can matter for which of several errors a query gives, and
  behind a full `LIMIT` for whether it gives one.
- A memory limit for joins, aggregates and sorts, which write to temporary files when they reach it.
- Tables in one file, format 1: dictionaries, run lengths, packed numbers, zone maps, and a checksum for each part.
- CSV files with types that are found, and a list of all records that do not fit.
- Plans, decisions and measurements as one JSON document, version 4, with a schema.

**Command line** for Windows and Linux: queries, a shell, files, `EXPLAIN ANALYZE`, forced orders of joins.

**Studio** in the browser, in English and Turkish, with the same engine as WebAssembly: the plan, the reasons for it, what
each rule changed, and a timeline of the workers. It works without a server and, after the first visit, without a
network.

**Systems**

- Windows 10 or later, x64. `quarry.exe` needs nothing else.
- Linux, x86-64, with glibc 2.38 or later and `libgcc_s.so.1`: Ubuntu 24.04, Debian 13, Fedora 39 and later ones have
  both. Not Alpine, and not older systems such as Ubuntu 22.04, Debian 12 or RHEL 9. There,
  [build it](README.md) from the source.
- The archive of the studio is a static page for any web server.
- `SHA256SUMS` has the checksums: `sha256sum --check --ignore-missing SHA256SUMS`.
