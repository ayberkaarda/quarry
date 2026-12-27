// The engine runs here, so that a long query does not stop the page.
import type { Answer, TableInfo } from "./api.ts";
import { Core, engineError, type CreateModule } from "./core.ts";
import type { FromWorker, Request, ToWorker } from "./protocol.ts";

const send = (message: FromWorker) => {
  postMessage(message);
};
const messageOf = (problem: unknown) => (problem instanceof Error ? problem.message : String(problem));

/** Compiles the engine while it is loaded. */
async function compile(address: string): Promise<WebAssembly.Module> {
  // Asks the server whether it has changed, so that both files are of the same release.
  const response = await fetch(address, { cache: "no-cache" });
  if (!response.ok || !response.body) throw new Error(`the server gave ${String(response.status)} for ${address}`);
  // The length of a compressed file says nothing about the bytes that come out.
  const length = response.headers.has("Content-Encoding") ? null : response.headers.get("Content-Length");
  const totalBytes = length === null ? null : Number(length);
  let loadedBytes = 0;
  const counter = new TransformStream<Uint8Array<ArrayBuffer>, Uint8Array<ArrayBuffer>>({
    transform(chunk, controller) {
      loadedBytes += chunk.length;
      send({ is: "loading", loadedBytes, totalBytes });
      controller.enqueue(chunk);
    },
  });
  const counted = new Response(response.body.pipeThrough(counter), { headers: { "Content-Type": "application/wasm" } });
  return WebAssembly.compileStreaming(counted);
}

async function load(address: string): Promise<Core> {
  const compiled = compile(address.replace(/\.mjs$/, ".wasm"));
  const [module] = await Promise.all([
    fetch(address, { cache: "no-cache" }).then(() => import(/* @vite-ignore */ address) as Promise<{ default: CreateModule }>),
    compiled,
  ]);
  return Core.start(module.default, await compiled);
}

/**
 * A worker gets no message while the engine runs. But it can ask for an address that the page has made, and
 * the page takes the address back to cancel. That needs no shared memory, which this page cannot have.
 */
function isGone(ticket: string): boolean {
  const request = new XMLHttpRequest();
  try {
    request.open("GET", ticket, false);
    request.send();
    return request.status !== 200;
  } catch {
    return true;
  }
}

/** Not more often than a person can see. */
function rarely(report: (share: number) => void): (share: number) => void {
  let last = 0;
  return (share) => {
    const now = performance.now();
    if (now - last < 50) return;
    last = now;
    report(share);
  };
}

async function answer(core: Core, request: Request): Promise<Answer<unknown>> {
  const progress = rarely((share) => {
    send({ is: "progress", share });
  });
  switch (request.ask) {
    case "sample":
      return core.openSample();
    case "tables":
      return core.tables();
    case "storage":
      return core.storage(request.table);
    case "dropTable":
      return core.dropTable(request.table);
    case "inspectCsv": {
      const id = await core.addCsv(request.file, (share) => {
        progress(share);
        return !core.isCancelled();
      });
      if (!id.ok) return id;
      const draft = core.inspectCsv(id.value, request.options);
      if (!draft.ok) core.dropCsv(id.value);
      return draft;
    }
    case "reinspectCsv":
      return core.inspectCsv(request.draft, request.options);
    case "checkCsv":
      core.onShare = progress;
      return core.checkCsv(request.draft, request.columns);
    case "keepCsv":
      return core.keepCsv(request.draft, request.table);
    case "dropCsv":
      core.dropCsv(request.draft);
      return { ok: true, value: null };
    case "prepare":
      return core.prepare(request.text, request.options);
    case "run":
      return core.run(request.text, request.options);
    case "rows":
      return core.rows(request.result, request.begin, request.count);
    case "freeResult":
      core.freeResult(request.result);
      return { ok: true, value: null };
  }
}

const changesTables: readonly Request["ask"][] = ["sample", "dropTable", "keepCsv", "run"];

let core: Core | undefined;

async function receive(message: ToWorker): Promise<void> {
  if (message.is === "start") {
    try {
      core = await load(message.address);
      send({ is: "started", answer: { ok: true, value: core.info() } });
    } catch (problem) {
      const hint = "look at the connection and load the page again";
      const error = engineError("engine", `the engine could not be loaded: ${messageOf(problem)}`, hint);
      send({ is: "started", answer: { ok: false, error } });
    }
    return;
  }
  if (!core) return;
  try {
    core.isCancelled = () => isGone(message.ticket);
    const result = await answer(core, message.request);
    let tables: TableInfo[] | null = null;
    if (changesTables.includes(message.request.ask)) {
      core.isCancelled = () => false;
      const now = core.tables();
      if (now.ok) tables = now.value;
    }
    send({ is: "reply", answer: result, tables });
  } catch (problem) {
    // Errors are answers, so this is a mistake in the engine, or its stack is full.
    send({ is: "crashed", detail: messageOf(problem) });
  }
}

addEventListener("message", (event: MessageEvent<ToWorker>) => void receive(event.data));
