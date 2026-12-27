# The engine in the browser

`just browser` compiles the same sources as the native program to WebAssembly, and [wasm/exports.cpp](../../wasm/exports.cpp)
exports what the studio needs as C functions. This page says how the page of the studio talks to them, and what is
different from the native program.

```
page                          worker                         WebAssembly
client.ts   -- request -->    worker.ts   -- calls -->       exports.cpp
            <-- reply ---     core.ts     <-- JSON ---       engine/api/studio.cpp
```

- [api.ts](../../studio/src/engine/api.ts) is the contract: everything that the page can ask, with its types.
- The engine runs in a worker, so a query never stops the page. The client sends one request at a time and keeps the
  others in a queue.
- `Studio` in [engine/api/studio.hpp](../../engine/api/studio.hpp) answers each request with JSON. It is a part of the
  engine and not of the browser build, so its tests also run natively and with the sanitizers.
- Rows of a result stay in the memory of the engine. The page asks for the ones that it shows, at most 10,000 at once.
- The engine counts bytes of UTF-8, and JavaScript counts UTF-16 units. `core.ts` changes every place in an answer, so
  the page can cut the text of a query with it.

## Cancel

A worker sees no message while a request runs. The usual way out is memory that both threads share, but a browser allows
that only if the server sends certain headers, and a static host does not send them. Without them there are three
ways: to end the worker, which loses all tables; to run in slices and look for messages in between, which every loop of the
engine would have to be written for; or to let the running engine ask somebody. The studio does the last:

1. For each request the page makes a `blob:` address, and the worker gets it with the request.
2. The loops of the engine ask their token whether to stop, as they do natively. In the browser the token asks back every
   20 ms: the worker loads the address with a synchronous request. This takes about half a millisecond, and nothing
   leaves the browser.
3. To cancel, the page takes the address back. The next request for it fails, and the query ends with the error
   `cancelled`, as it does natively after Ctrl+C. The statement that was stopped has changed no table. What earlier
   statements of the same text have done stays, and the answer says what that is.
4. Requests that wait behind it are cancelled too, so one cancel ends a plan and the run after it. Only short ones that
   read rows or tidy up are still done.

If a request does not end within five seconds after that, the client ends the worker and says which tables are lost.
No request that we know needs this. [ADR 0009](../adr/0009-cancel-in-the-browser.md) has the reasons.

## Memory

The memory of the engine grows when it needs more, up to 2 GB. If there is no more, the standard library throws, and
`guarded` makes an error of it. So a query or a file that is too large ends with an error, and the engine goes on. For this
the build has the exceptions of WebAssembly. The unit tests let every single allocation fail, also in this build.

There are no temporary files. A query with a memory limit that is too small ends with an error that names the step.

A CSV file is copied into this memory as a whole, and it stays there until its table is kept.

## Measurements

An AMD Ryzen 5 7600 with Windows 11, 2026-12-27. `just e2e` measures the times again and fails if one is over its limit.

| | | Limit |
|---|---:|---:|
| `quarry.wasm`, with gzip | 0.83 MB | 3 MB for both files |
| `quarry.wasm`, with Brotli | 0.60 MB | |
| `quarry.wasm`, unpacked | 2.36 MB | |
| `quarry.mjs`, with gzip | 4 KB | |
| From the ready engine to the first rows: make 750,000 sample rows and run a query | 0.25 s | 1 s |
| From `cancel` to the end of the query, 8 moments | 3 to 26 ms | 100 ms |

The times are those of headless Chromium, build 1260 of Playwright. Firefox and WebKit take 0.21 and 0.26 s to the first rows, and at most 20 and
44 ms for a cancel. Only Chromium is part of `just e2e`; `QUARRY_BROWSERS` names others.

## Plans from files

The page also opens documents that the command line has written with `EXPLAIN (ANALYZE, FORMAT JSON)`. Nobody knows who has
made such a file. [document.ts](../../studio/src/engine/document.ts) compares everything with
[the schema](../../schema/plan.schema.json), and then looks at what a schema cannot say:

- The page draws one row for each worker, line, step and part, so their numbers have limits: 16 MB for the file, 1,024
  threads, 2,000 steps in a plan, 20,000 nodes in the syntax tree, and 10,000 lines in the query.
- The depths of the steps make a tree, and every step that something names exists.
- Every place lies inside of the query, on the line that it names.
- Workers, morsels and times fit into their pipeline, and the pipelines into the time of the query.

## The sample

`quarry --sample` makes the same tables as the studio: what invented radio stations have played in one year. The generator is
[engine/api/sample.cpp](../../engine/api/sample.cpp). It uses only whole numbers, so all compilers give the same rows, and a test
compares their checksums. The records of the last year are 2 % of the tracks and have 41 % of the plays. The statistics of
single columns cannot know that, so the estimate for them is wrong on purpose. The queries are in
[sample-queries.json](../../studio/src/engine/sample-queries.json), and the tests compare their results with DuckDB.
