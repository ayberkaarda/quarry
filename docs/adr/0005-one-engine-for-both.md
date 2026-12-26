# 0005: One engine for the command line and the browser

Status: accepted, 2026-12-26

## Context

The studio explains why a plan was chosen. An explanation of a different engine would be worthless.

## Decision

The same sources are compiled to a native program and to WebAssembly. The optimiser returns a log of its decisions and the executor a trace; the studio only draws them.

## Alternatives

- A server with the native engine: faster, but visitors would send their files somewhere, and somebody would have to run it.

## Consequences

- The browser version has one thread: threads there need response headers that static hosts do not let us set. Timings in the browser are marked.
- Vector code goes through a small wrapper, because WebAssembly has 128 bits and the native processors have more.
- Files, threads and clocks are used only through interfaces that the browser build can replace.
