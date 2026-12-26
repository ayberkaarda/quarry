# 0001: C++23 and no runtime dependencies

Status: accepted, 2026-12-26

## Context

The engine needs control over memory layout, vector instructions and threads, on Windows, Linux and in the browser. It is also meant to be read.

## Decision

The engine is written in C++23 without compiler extensions and links nothing but the standard library. Clang with libc++ builds it on Linux and for the browser, MSVC on Windows. Everything that makes a database, such as the parser, the hash table, the encodings and the scheduler, is written here.

## Alternatives

- Rust: the same speed with fewer ways to damage memory, but vector instructions and unusual memory layouts need `unsafe` in exactly the parts that matter. Sanitizers and fuzzing have to give the assurance here.
- Libraries for parts, such as a parser generator or a hash map: less work, but these parts are the subject of the project.

## Consequences

- Only features that all three compilers have can be used. A test compiles them, and [DECISIONS](../DECISIONS.md) lists what is missing.
- Address, undefined-behaviour and thread sanitizers run on every pull request.
