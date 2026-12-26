# 0003: An own file format, not Parquet

Status: accepted, 2026-12-26

## Context

Loaded tables have to be stored with encodings, statistics and checksums.

## Decision

Tables are written to `.qry` files in a format of this project: row groups, one segment for each column, an encoding, the smallest and largest value and a checksum for each segment.

## Alternatives

- Parquet: files from elsewhere could be read directly. But its reader needs Thrift, several compression libraries and the rules for nested data, which is a project of its own.

## Consequences

- Data comes in as CSV.
- Encodings can be chosen so that filters work on encoded data.
