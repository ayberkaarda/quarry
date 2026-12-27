// @vitest-environment node
// What the client does with a worker that does what the test says. browser/engine.spec.ts has the real one.
import { afterEach, beforeEach, expect, test, vi } from "vitest";
import type { Answer, EngineState, TableInfo } from "./api.ts";
import { createEngine } from "./client.ts";
import { engineError } from "./core.ts";
import type { FromWorker, Request, ToWorker } from "./protocol.ts";

class FakeWorker extends EventTarget {
  static latest: FakeWorker;
  readonly sent: ToWorker[] = [];
  ended = false;
  constructor() {
    super();
    FakeWorker.latest = this;
  }
  postMessage(message: ToWorker): void {
    this.sent.push(message);
  }
  terminate(): void {
    this.ended = true;
  }
  say(data: FromWorker): void {
    this.dispatchEvent(new MessageEvent("message", { data }));
  }
  reply(answer: Answer<unknown> = { ok: true, value: null }, tables: TableInfo[] | null = null): void {
    this.say({ is: "reply", answer, tables });
  }
  get asked(): Request["ask"][] {
    return this.sent.flatMap((message) => (message.is === "request" ? [message.request.ask] : []));
  }
  /** The address of the request that runs. */
  get ticket(): string {
    const last = this.sent.at(-1);
    if (last?.is !== "request") throw new Error("no request was sent");
    return last.ticket;
  }
}

const tickets = new Set<string>();
const table: TableInfo = { name: "mine", rows: 1, columns: [], origin: "query" };
const cancelled: Answer<never> = { ok: false, error: engineError("cancelled", "the query was cancelled") };
const codeOf = async (answer: Promise<Answer<unknown>>) => {
  const given = await answer;
  return given.ok ? "ok" : given.error.code;
};

beforeEach(() => {
  let last = 0;
  tickets.clear();
  vi.useFakeTimers();
  vi.stubGlobal("Worker", FakeWorker);
  vi.spyOn(URL, "createObjectURL").mockImplementation(() => {
    last += 1;
    tickets.add(`blob:${String(last)}`);
    return `blob:${String(last)}`;
  });
  vi.spyOn(URL, "revokeObjectURL").mockImplementation((ticket) => void tickets.delete(ticket));
});
afterEach(() => {
  vi.useRealTimers();
  vi.unstubAllGlobals();
  vi.restoreAllMocks();
});

function start() {
  const engine = createEngine({ address: "quarry.mjs", patienceMs: 1000 });
  const worker = FakeWorker.latest;
  const states: EngineState[] = [];
  engine.subscribe(() => states.push(engine.getState()));
  const ready = () => {
    worker.say({ is: "started", answer: { ok: true, value: { version: "1", threads: 1, mostMemoryBytes: 1 } } });
  };
  return { engine, worker, states, ready };
}

test("cancel takes the address of the request back", async () => {
  const { engine, worker, ready } = start();
  ready();
  const run = engine.run("select 1");
  const { ticket } = worker;
  expect(tickets).toContain(ticket);
  const outcome = engine.cancel();
  expect(tickets).not.toContain(ticket);
  expect(engine.getState()).toEqual({ phase: "cancelling" });
  worker.reply(cancelled);
  expect(await codeOf(run)).toBe("cancelled");
  expect((await outcome).kind).toBe("cancelled");
  expect(engine.getState()).toEqual({ phase: "ready" });
});

test("one cancel ends what runs and what waits", async () => {
  const { engine, worker, states, ready } = start();
  ready();
  const answers = [engine.prepare("select 1"), engine.run("select 1"), engine.rows(1, 0, 1), engine.dropCsv(1)].map(codeOf);
  states.length = 0;
  const outcome = engine.cancel();
  // Asked after the cancel, so it is meant.
  const later = codeOf(engine.run("select 2"));
  // The first one was quicker than the cancel.
  worker.reply();
  expect(worker.asked).toEqual(["prepare", "rows"]);
  worker.reply();
  worker.reply();
  expect(worker.asked).toEqual(["prepare", "rows", "dropCsv", "run"]);
  worker.reply();
  expect(await Promise.all(answers)).toEqual(["ok", "cancelled", "ok", "ok"]);
  expect((await outcome).kind).toBe("cancelled");
  expect(await later).toBe("ok");
  expect(states).toEqual([{ phase: "cancelling" }, { phase: "busy", request: "run" }, { phase: "ready" }]);
});

test("a short request that runs is not cancelled, but what waits behind it", async () => {
  const { engine, worker, ready } = start();
  ready();
  const rows = codeOf(engine.rows(1, 0, 1));
  const run = codeOf(engine.run("select 1"));
  expect(engine.getState()).toEqual({ phase: "busy", request: "run" });
  const outcome = engine.cancel();
  expect(tickets).toContain(worker.ticket);
  worker.reply();
  expect([await rows, await run, (await outcome).kind]).toEqual(["ok", "cancelled", "cancelled"]);
  expect(engine.getState()).toEqual({ phase: "ready" });
  expect((await engine.cancel()).kind).toBe("idle");
});

test("cancel works before the engine is there", async () => {
  const { engine, worker, ready } = start();
  const run = engine.run("select 1");
  expect((await engine.cancel()).kind).toBe("cancelled");
  expect(await run).toMatchObject({ ok: false, error: { code: "cancelled" }, done: { statements: 0, tables: [] } });
  ready();
  expect(worker.asked).toEqual([]);
});

test("a run that did not begin says which tables there are", async () => {
  const { engine, worker, ready } = start();
  ready();
  const first = engine.run("create table mine as select 1");
  const second = engine.run("drop table mine");
  worker.reply({ ok: true, value: {} }, [table]);
  await first;
  void engine.cancel();
  worker.reply(cancelled);
  const third = engine.run("select 1");
  const fourth = engine.run("select 1");
  void engine.cancel();
  expect(await fourth).toMatchObject({ ok: false, done: { statements: 0, messages: [], tables: [table] } });
  worker.reply(cancelled);
  await Promise.all([second, third]);
});

test("an engine that has ended says which tables are lost", async () => {
  for (const reason of ["crash", "cancel"] as const) {
    const { engine, worker, ready } = start();
    ready();
    void engine.run("create table mine as select 1");
    worker.reply({ ok: true, value: {} }, [table]);
    const [run, queued] = [engine.run("select 1"), engine.run("select 2")];
    if (reason === "crash") worker.say({ is: "crashed", detail: "unreachable" });
    else {
      void engine.cancel();
      vi.advanceTimersByTime(999);
      expect(engine.getState().phase).toBe("cancelling");
      vi.advanceTimersByTime(1);
    }
    expect(worker.ended).toBe(true);
    expect(engine.getState()).toMatchObject({ phase: "stopped", notice: { reason, lostTables: [table] } });
    expect(await run).toMatchObject({ ok: false, error: { code: "engine" }, done: { tables: [] } });
    expect(await codeOf(queued)).toBe(reason === "crash" ? "engine" : "cancelled");
    expect(await engine.run("select 3")).toMatchObject({ ok: false, done: { tables: [] } });
  }
});
