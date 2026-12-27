# 0009: The running engine asks whether it was cancelled

Status: accepted, 2026-12-27

## Context

A query in the browser has to stop within 100 ms, as it does natively, and the tables have to stay. The engine runs in a
worker with one thread. While it runs, the worker gets no message. Memory that the page and the worker share needs two
response headers, which the host of the studio cannot send.

## Decision

The page gives a `blob:` address with every request. The check for a cancel, which all long loops have already, loads
this address with a synchronous request, at most every 20 ms. The page cancels by taking the address back.

## Alternatives

- **Ending the worker.** It is simple and fast, but all tables are lost, and a CSV file has to be read again. It is left
  for a request that does not stop within five seconds.
- **Running in slices.** Between two slices the worker could read messages. Every pipeline, sort and table of a join would
  have to stop in the middle and go on later. Emscripten can do this for any code by saving the stack, but the program
  becomes larger and slower.
- **A service worker that adds the headers.** Then shared memory is possible. But the first visit has to load the page twice,
  and where no service worker is allowed there would be no cancel.

## Consequences

- A cancel takes up to 20 ms longer than the loops need. The questions cost about 3 % of the time of a long query, and
  nothing in the first 20 ms.
- Browsers discourage synchronous requests in pages, but not in workers.
- Tests that watch the requests of the page see these addresses. They begin with `blob:` and never leave the browser.
