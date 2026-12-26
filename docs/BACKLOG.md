# Backlog

Ideas outside the scope of version 1, one line each.

- Window functions.
- Reading Parquet.
- Compression inside of texts. Three quarters of the bytes at scale 0.1 are texts that no encoding makes smaller.
- Adding rows to a table in a file without reading the old ones.
- Zone maps for `LIKE 'abc%'`.
- Conditions that follow from others: `a.x = b.y AND a.x < 10` also limits `b.y`.
- An outer join whose empty rows a later condition drops is an inner join, and a semi join with unique keys is one too.
- The hash table of a semi, anti or left join from the left side, if that is much smaller.
- Statistics for pairs of columns that depend on each other.
- Keeping blocks of memory for the next step of a query instead of giving them back to the system.
- Stopping `.save` with Ctrl+C.
