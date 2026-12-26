# 0002: Vectors pushed through pipelines

Status: accepted, 2026-12-26

## Context

An operator can handle one row at a time, one batch at a time, or a query can be compiled to machine code. Row at a time spends most of its time on calls between operators.

## Decision

Operators handle chunks of up to 2,048 values for each column. A pipeline pushes a chunk through its operators until one has to see all input, such as the build side of a join. Workers take small ranges of rows, so-called morsels, from the source of a pipeline.

## Alternatives

- Code generation: the fastest for long queries, but it needs a compiler at run time, which the browser does not offer in the same way, and the running code no longer resembles the plan that the studio shows.
- Pulling chunks from the top: simple, but each operator then needs a way to pause, and handing work to several threads is harder.

## Consequences

- Each operator can count rows, time and memory, which is what the plan view shows.
- Results must not depend on the size of a vector. Tests run with 1, 3 and 2,048 values.
