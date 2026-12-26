# 0006: Layout of the file: the list of tables at the end, a checksum for each segment

Status: accepted, 2026-12-26

## Context

[0003](0003-own-file-format.md) decided on an own format. It has to be written from start to end without going back, read
in parts, and give an error instead of a wrong result if a byte has changed. The browser has to read the same files.

## Decision

- One file has all tables of a database. Segments come first and the list of tables last, so a table is written row
  group by row group, and only one row group is in memory.
- The list has everything that is needed to skip a segment: place, encoding, zone map. Opening a file reads the header,
  the trailer and the list, and nothing else.
- Every segment has its own CRC-32C, and so has the list. Damage in one column does not stop a query over another one.
  CRC-32C finds each change of up to 32 neighbouring bits for certain, and its values are published.
- Numbers have their lowest byte first, and there is no padding. So the same tables give the same bytes everywhere.
- A row group has a fixed number of rows. Encodings work on whole segments and not on small blocks.
- A changed table is written again as a whole file, which then replaces the old one. Tables that have not changed are
  copied without decoding them.
- There is one version number for the whole format. A reader takes only the versions that it knows.

[file-format.md](../internals/file-format.md) has every byte.

## Alternatives

- One file for each table: simpler to write, but a database would be a folder, which is hard to send to somebody and hard
  to open in a browser.
- Changing a file in place, with a log for crashes: much faster for small changes to large files. But the engine loads
  and reads, and a log with recovery is a project of its own.
- A checksum with 64 bits, such as XXH64: faster, and it misses less. But for damage of a few bits CRC gives a promise and
  not only a small chance, and the time is small next to decoding.
- Blocks of 1,024 values with an encoding each, as in FastLanes: a chunk could be decoded alone. The gain counts for point
  lookups, which this engine does not have.

## Consequences

- Adding one row writes the whole file again. That is fine for files that are loaded once and read often, and it is
  the reason why the shell saves after each input and not after each statement.
- A file with many small tables has a list that is large for its rows, mostly because of the histograms.
- Tables with less than 122,880 rows have one row group, so zone maps can only skip them as a whole.
- A new encoding needs a new version, and older programs then refuse the file with a message.
