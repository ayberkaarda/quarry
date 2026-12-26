# The `.qry` file, version 1

One file has any number of tables. [tests/oracle/qry_reader.py](../../tests/oracle/qry_reader.py) is a second reader
that follows this page and nothing else; the tests compare it with the engine. Why the format is like this is in
[adr/0006](../adr/0006-layout-of-the-file.md).

## Conventions

- Numbers have their lowest byte first, whatever the machine does. `u8`, `u32` and `u64` have no sign, `i32` and `i64`
  are in two's complement, `f64` is IEEE 754 with all its bits, so `-0.0` and every kind of NaN stay what they are.
- `i128` is the low half as `u64` and then the high half as `i64`.
- `text` is its length in bytes as `u32` and then the bytes, in UTF-8 and without an end mark.
- `checksum` is CRC-32C (polynomial `1EDC6F41`, reflected, starting with `FFFFFFFF`, inverted at the end). The text
  `123456789` has `E3069283`.
- There are no gaps and no reserved bytes. Every byte has a meaning, and changing one is always noticed.

A **value** depends on the type of its column:

| Type | Number | Value |
|---|---:|---|
| `NULL`, a column of nothing but nulls without a type | 0 | none |
| `BOOLEAN` | 1 | `u8`, 0 or 1 |
| `INTEGER` | 2 | `i32` |
| `BIGINT` | 3 | `i64` |
| `DECIMAL(width, scale)` | 4 | the number without its point: `i64` up to 18 digits, else `i128` |
| `DOUBLE` | 5 | `f64` |
| `DATE` | 6 | `i32`, days since 1970-01-01, from the year 1 to 9999 |
| `TIMESTAMP` | 7 | `i64`, microseconds since 1970-01-01, in the same years |
| `VARCHAR` | 8 | `text` |

## The whole file

| Bytes | |
|---|---|
| 16 | header |
| any number | segments, one behind the other: for each table, for each row group, for each column |
| any number | list of tables |
| 16 | trailer |

**Header**

| Offset | | |
|---:|---|---|
| 0 | 8 bytes | `89 51 52 59 0D 0A 1A 0A`: not a text, and damaged if a program changes line breaks |
| 8 | `u32` | version of the format, 1 |
| 12 | `u32` | checksum of the 12 bytes before |

**Trailer**

| Offset | | |
|---:|---|---|
| 0 | `u32` | bytes of the list of tables, which ends where the trailer begins |
| 4 | `u32` | checksum of the list and of the four bytes with its length |
| 8 | 8 bytes | `0D 0A 51 52 59 45 4E 44` |

A reader starts at both ends. It refuses a version that it does not know, and a file whose segments do not end exactly
where the list of tables begins.

## The list of tables

A `u32` with the number of tables, and then for each table:

| | |
|---|---|
| `text` | name; no two are the same if the case of A to Z is ignored |
| `u64` | rows |
| `u32` | columns, at least one |
| for each column | see below |
| for each row group, for each column | the description of a segment |

A row group has 122,880 rows, and only the last one of a table has fewer. So the number of row groups follows from the
rows; a table without rows has none.

**Column**

| | |
|---|---|
| `text` | name, different from the others of the table in the same way |
| `u8`, `u8`, `u8` | number of the type, and width and scale of a `DECIMAL`, else 0 |
| `u64` | estimate of the different values |
| `u32` | values in the sample for the next parts |
| `u8`, then values | histogram: 65 values in ascending order, or 0 if the sample has no value. The first is the smallest value of the column, the last one the largest |
| `u8`, then values | most common values, at most 32, the most frequent first |
| `u32` for each of them | how often it was in the sample |

Texts longer than 64 bytes are cut in the histogram, at the last character that fits.
[statistics.md](statistics.md) says what the numbers mean and how wrong they can be.

**Description of a segment**

| | |
|---|---|
| `u32` | bytes in the file |
| `u32` | checksum of these bytes |
| `u32` | nulls |
| `u8` | encoding, see below |
| 5 × `u32` | bytes that the writer expected for the encodings 0 to 4 after looking at a sample. `FFFFFFFF` if the encoding is not possible. Only to explain the choice |
| `u8` | bit *n* is set if encoding *n* was tried and was larger than another |
| value, value | zone map: the smallest and the largest value. Missing if there are only nulls |

Zone maps, histograms and common values use the order of the engine: `-0.0` equals `0.0`, NaN is above all other
numbers, texts are compared byte by byte. A text of more than 32 bytes is cut in a zone map at the last character that
fits. The largest value then gets one byte `FF` behind it, which is no UTF-8 and is above everything that begins with
the rest. So both bounds hold, but need not be values of the column.

The place of a segment is not stored: the first one begins at byte 16, and each of the others behind the one before.

## Segments

A segment with only nulls has no bytes and the encoding 1. Otherwise:

1. If there are nulls, but not only nulls, one bit for each row, the lowest bit of the first byte first: 1 for a value,
   0 for a null. The bits behind the last row are 0.
2. The values that are not null, *n* of them, in one of the encodings.

**Packed numbers** have the same number of bits each, 0 to 64, without gaps between them. The first one begins at the
lowest bit of the first byte. The last byte is filled with zeros. Numbers with 0 bits need no bytes and are all 0.

**A list** of *m* values is, for `VARCHAR`:

| | |
|---|---|
| `u32` | length of the shortest text |
| `u8` | bits of a length, at most 32 |
| *m* packed numbers | length of each text minus that of the shortest |
| the rest | all texts without anything between them |

and for all other types *m* values one after the other.

| Number | Encoding | Bytes |
|---:|---|---|
| 0 | plain | a list of *n* values |
| 1 | constant | one value for all rows. A text here has no length in front of it, because it is all of the rest |
| 2 | run length | `u32` runs, `u8` bits, for each run a packed number with its rows minus one, and a list with the value of each run |
| 3 | frame of reference | the smallest value, `u8` bits, and *n* packed numbers with the distance to it. Not for `DOUBLE` and `VARCHAR` |
| 4 | dictionary | `u32` entries, a list of them, `u8` bits, and *n* packed numbers, the entry of each row counted from 0 |

With an `i128`, frame of reference can need more than 64 bits. Then there are *n* packed numbers with the low 64 bits,
and behind them, beginning with a new byte, *n* packed numbers with the other bits.

Values are the same for run length and dictionary only if all their bits are, so `-0.0` and `0.0` are two entries.

## How the writer chooses

1. It counts exactly what plain, constant and frame of reference need. For run length and dictionary it looks at 16
   blocks of 256 neighbours, spread over the segment, and estimates the runs and the different values.
2. It writes the encoding with the smallest number. If the result is larger than the next smallest number, the sample was
   wrong, and it writes that one too and keeps the smaller one, and so on.

So no segment is larger than plain. The estimates stay in the file, and `.columns TABLE` in the shell shows them.

## What a reader has to check

A right checksum only says that the bytes are those that somebody has written. The engine also checks, before it uses
them, that

- every number of bytes, rows, runs, entries or bits is possible for the bytes that are left. Nothing is allocated from
  a number of the file alone,
- a type has possible digits, and a value is possible for its type: a `BOOLEAN` is 0 or 1, a `DECIMAL` has not too many
  digits, a day is in the years 1 to 9999, a text is UTF-8,
- the marks of the nulls have as many zeros as the description says, runs add up to the rows, and no row has an entry
  that does not exist,
- a segment ends with its last value, and unused bits are zero,
- a histogram has 65 values that ascend, or none if the sample has none, and then there are no common values either,
- there are at most 32 common values, each was in the sample, none more often than the one before, and together not more
  often than the sample has values,
- the smallest value of a zone map is not above the largest one.

A small file can still have many rows. While they are read, only a few row groups are in memory, but
`CREATE TABLE AS`, `ORDER BY` and joins keep rows. Equal texts next to each other, and equal texts of 64 bytes or more
anywhere in a column, are kept once, as in the file. What is left is up to 80 bytes for each row and column, so one
constant segment of a few bytes can become 2 MB for numbers, and `min` or `max` of a text keeps a copy for each group.
There is no limit on that memory yet. If the system has no more, the statement ends with an error and the tables stay
as they were; in the browser, which has no exceptions here, the program ends and the page has to load it again.

It does not check that a zone map or the statistics tell the truth, because that would take a look at every value. With
such a file queries can give wrong rows, but nothing worse. `.check` in the shell reads everything and compares zone
maps with the values.

An error names the table, the column and the row group. Row groups are counted from 1 in messages, here from 0.

## How a file is replaced

A file is written to `NAME.unfinished` in the same folder. When it is complete, the system is asked to store it, and
then it takes the name of the old one in one step. So there is always the old or the new file under the name, also after
a crash or on a full disk. An unfinished file that a crash has left is written over the next time.

- Two programs cannot write the same file at once, and a program that has read an older version of the file does not
  write over the newer one.
- A program that is still reading the old file keeps it until it is done.
- Somebody who opens the file at any moment gets the old or the new one, and is never refused because it is being
  replaced.
- Some file systems, mostly of networks, do not promise that a name changes in one step. The browser has no files that
  outlive the page.

What a program sees that saves with `Database::save` or `save_as`:

| Step that fails | Answer | File | Database |
|---|---|---|---|
| `NAME.unfinished` cannot be created, or another program writes it | error | old | all changes in memory, not saved |
| the old file cannot be read, or is not the one that was opened | error | old | the same |
| a table cannot be written, or was damaged in the old file | error | old | the same |
| the system cannot store the file, or not give it its name | error | old | the same |
| *from here on the file has its name* | | | |
| the folder cannot be stored (Linux) | saved | new; a power failure right now can bring back the old one | saved |
| the new file cannot be opened | saved | new | saved. The rows stay where they were, so queries answer the same. Each access tries again to open the file, and then their memory is free |
| somebody else has written the file before it could be opened | saved | theirs | saved. The rows stay where they were, and the next save is refused because the file has changed |

The mark that tells whether somebody else has changed the file is known from writing it, and is not read again.
