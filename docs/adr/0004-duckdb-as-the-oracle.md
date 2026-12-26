# 0004: DuckDB only checks results

Status: accepted, 2026-12-26

## Context

A result can be wrong without looking wrong. Something independent has to say what is right.

## Decision

Tests run the same query in DuckDB and compare types, nulls and values. DuckDB also generates the tables derived from TPC-H and is the reference for speed. It is a package of the test harness and is never linked.

## Alternatives

- Expected results written by hand: kept for small cases, but nobody writes them for random queries.
- PostgreSQL: also a good judge, but it needs a server, and its speed says nothing about an analytical engine.

## Consequences

- Where DuckDB differs from the SQL standard or is wrong, the case is documented instead of copied.
- No code of DuckDB is used here.
