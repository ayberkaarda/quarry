// The client, its worker and the compiled engine in a real browser.
import { expect, test, type Page } from "@playwright/test";
import type { Answer, EngineState, StudioEngine } from "../api.ts";
import type {} from "./page.ts";

declare global {
  interface Window {
    engine: StudioEngine;
    states: EngineState[];
    value: <T>(answer: Answer<T>) => T;
  }
}

/** Opens the page and makes an engine, whose states are written down. */
async function open(page: Page, options: { patienceMs?: number } = {}): Promise<void> {
  await page.goto("./");
  await page.waitForFunction(() => "tools" in window);
  await page.evaluate((chosen) => {
    window.engine = window.tools.createEngine(chosen);
    window.states = [window.engine.getState()];
    window.engine.subscribe(() => window.states.push(window.engine.getState()));
    window.value = (answer) => {
      if (!answer.ok) throw new Error(answer.error.message);
      return answer.value;
    };
  }, options);
}

test("the engine starts, and nothing leaves the page", async ({ page, baseURL }) => {
  const foreign: string[] = [];
  const problems: string[] = [];
  page.on("request", (request) => {
    if (!request.url().replace("blob:", "").startsWith(baseURL ?? "")) foreign.push(request.url());
  });
  page.on("pageerror", (error) => problems.push(error.message));
  await open(page);
  const info = await page.evaluate(async () => window.value(await window.engine.info()));
  expect(info).toMatchObject({ threads: 1, mostMemoryBytes: 2 ** 31 });
  expect(info.version).toMatch(/^\d+\.\d+\.\d+$/);
  const states = await page.evaluate(() => window.states);
  const loading = states.filter((state) => state.phase === "starting");
  expect(loading[0]).toEqual({ phase: "starting", loadedBytes: 0, totalBytes: null });
  expect(loading.at(-1)?.loadedBytes).toBeGreaterThan(1_000_000);
  expect(states.at(-1)).toEqual({ phase: "ready" });
  await page.evaluate(async () => window.value(await window.engine.run("select 1")));
  expect(foreign).toEqual([]);
  expect(problems).toEqual([]);
});

test("the first result is there within a second after the engine", async ({ page }) => {
  await open(page);
  const { milliseconds, rows, states } = await page.evaluate(async () => {
    const { engine, tools, value } = window;
    value(await engine.info());
    window.states.length = 0;
    const begin = performance.now();
    // Not waiting for the first one: requests wait for each other.
    const [tables, ran] = await Promise.all([engine.openSample(), engine.run(tools.sampleQueries[0]?.sql ?? "")]);
    value(tables);
    const rows = value(await engine.rows(value(ran).result?.id ?? 0, 0, 100));
    return { milliseconds: performance.now() - begin, rows, states: window.states };
  });
  console.log(`first result: ${milliseconds.toFixed(0)} ms`);
  expect(milliseconds).toBeLessThan(1000);
  expect(rows.map(([region]) => region).toSorted()).toEqual(["Coast", "Hills", "Islands", "Plain", "Valley"]);
  expect(states).toEqual([
    { phase: "busy", request: "sample" },
    { phase: "busy", request: "run" },
    { phase: "ready" },
  ]);
});

test("cancel stops a query within 100 ms, and the tables stay", async ({ page }) => {
  await open(page);
  const outcomes = await page.evaluate(async () => {
    const { engine, tools, value } = window;
    value(await engine.openSample());
    const text = tools.sampleQueries.find(({ shows }) => shows === "long run")?.sql ?? "";
    const outcomes = [];
    for (const wait of [0, 5, 60, 137, 250, 400, 555, 800]) {
      const run = engine.run(text);
      await new Promise((done) => setTimeout(done, wait));
      const [first, second] = await Promise.all([engine.cancel(), engine.cancel()]);
      const answer = await run;
      outcomes.push({ ...first, second: second.kind, code: answer.ok ? "" : answer.error.code });
    }
    const idle = await engine.cancel();
    return { outcomes, idle, tables: value(await engine.tables()).length, phases: window.states.map(({ phase }) => phase) };
  });
  console.log(`cancel: ${outcomes.outcomes.map(({ milliseconds }) => milliseconds.toFixed(0)).join(", ")} ms`);
  for (const { milliseconds, ...rest } of outcomes.outcomes) {
    expect(rest).toEqual({ kind: "cancelled", second: "cancelled", code: "cancelled" });
    expect(milliseconds).toBeLessThan(100);
  }
  expect(outcomes.idle.kind).toBe("idle");
  expect(outcomes.tables).toBe(4);
  expect(outcomes.phases).toContain("cancelling");
  expect(outcomes.phases.at(-1)).toBe("ready");
});

test("one cancel ends a plan and the run behind it, and the answer says what is done", async ({ page }) => {
  await open(page);
  const found = await page.evaluate(async () => {
    const { engine, tools, value } = window;
    value(await engine.openSample());
    const long = tools.sampleQueries.find(({ shows }) => shows === "long run")?.sql ?? "";
    const both = [];
    for (const ask of [() => engine.prepare(long), () => engine.storage("plays")]) {
      const [first, run] = [ask(), engine.run(long)];
      const { kind, milliseconds } = await engine.cancel();
      const answer = await run;
      await first;
      both.push({ kind, quick: milliseconds < 100, code: answer.ok ? "" : answer.error.code });
    }
    const script = engine.run(`create table kept as select 1 as a; ${long}`);
    await new Promise((done) => setTimeout(done, 200));
    await engine.cancel();
    const answer = await script;
    if (answer.ok) throw new Error("the script was not cancelled");
    return { both, code: answer.error.code, done: answer.done, tables: value(await engine.tables()) };
  });
  const expected = { kind: "cancelled", quick: true, code: "cancelled" };
  expect(found.both).toEqual([expected, expected]);
  expect(found.code).toBe("cancelled");
  expect(found.done).toMatchObject({ statements: 1, messages: ["table kept created with 1 rows"] });
  expect(found.done.tables.map(({ name }) => name)).toContain("kept");
  expect(found.done.tables).toEqual(found.tables);
});

test("an engine that does not stop is ended, and says what is lost", async ({ page }) => {
  await open(page, { patienceMs: 200 });
  const { outcome, code, done, waiting, stopped, after } = await page.evaluate(async () => {
    const { engine, tools, value } = window;
    value(await engine.run("create table mine as select 1 x"));
    value(await engine.openSample());
    const run = engine.run(tools.sampleQueries.find(({ shows }) => shows === "long run")?.sql ?? "");
    const queued = engine.tables();
    await new Promise((done) => setTimeout(done, 100));
    const revoke = URL.revokeObjectURL.bind(URL);
    URL.revokeObjectURL = () => undefined; // so the worker never sees the cancel
    const outcome = await engine.cancel();
    URL.revokeObjectURL = revoke;
    const answer = await run;
    const waiting = await queued;
    const stopped = engine.getState();
    const refused = await engine.tables();
    value(await engine.restart());
    return {
      outcome,
      code: answer.ok ? "" : answer.error.code,
      done: answer.ok ? null : answer.done,
      waiting: waiting.ok || refused.ok,
      stopped,
      after: value(await engine.tables()),
    };
  });
  expect(outcome.kind).toBe("stopped");
  expect(code).toBe("engine");
  expect(done).toEqual({ statements: 0, messages: [], tables: [] });
  expect(waiting).toBe(false);
  if (stopped.phase !== "stopped") throw new Error(`the state is ${stopped.phase}`);
  expect(stopped.notice.reason).toBe("cancel");
  expect(stopped.notice.lostTables.map(({ name, origin }) => `${name} ${origin}`)).toEqual([
    "credits sample",
    "mine query",
    "plays sample",
    "stations sample",
    "tracks sample",
  ]);
  expect(after).toEqual([]);
});

test("an engine that cannot be loaded can be started again", async ({ page }) => {
  await page.route("**/engine/quarry.wasm", (route) => route.fulfill({ status: 404 }));
  await open(page);
  const failed = await page.evaluate(async () => {
    const info = await window.engine.info();
    const run = await window.engine.run("select 1");
    return { info, run, state: window.engine.getState() };
  });
  expect(failed.info).toMatchObject({ ok: false, error: { code: "engine" } });
  expect(failed.run).toEqual({ ...failed.info, done: { statements: 0, messages: [], tables: [] } });
  expect(failed.state.phase).toBe("failed");
  await page.unroute("**/engine/quarry.wasm");
  const again = await page.evaluate(async () => {
    window.value(await window.engine.restart());
    return { run: await window.engine.run("select 1"), state: window.engine.getState() };
  });
  expect(again.run.ok).toBe(true);
  expect(again.state.phase).toBe("ready");
});

test("a CSV file becomes a table, and reading it can be cancelled", async ({ page }) => {
  await open(page);
  const result = await page.evaluate(async () => {
    const { engine, value } = window;
    const line = "1234,some text that is a little longer,2026-01-01\n";
    const file = new File(["id,text,day\n", ...Array<string>(60).fill(line.repeat(20_000)), "x,y\n"], "a file.csv");
    const phases = new Set<string>();
    const shares: number[] = [];
    const progress = ({ phase, share }: { phase: string; share: number }) => {
      phases.add(phase);
      shares.push(share);
    };
    const draft = value(await engine.inspectCsv(file, {}, progress));
    const cancelled = [];
    for (const wait of [20, 200]) {
      const check = engine.checkCsv(draft.id, draft.columns);
      await new Promise((done) => setTimeout(done, wait));
      cancelled.push(await engine.cancel());
      await check;
    }
    const check = value(await engine.checkCsv(draft.id, draft.columns, progress));
    const table = value(await engine.keepCsv(draft.id, draft.tableName));
    return { phases: [...phases], shares, cancelled, check, table };
  });
  expect(result.phases).toEqual(["reading", "checking"]);
  expect(Math.max(...result.shares)).toBeLessThanOrEqual(1);
  console.log(`cancel while reading: ${result.cancelled.map(({ milliseconds }) => milliseconds.toFixed(0)).join(", ")} ms`);
  for (const { kind, milliseconds } of result.cancelled) {
    expect(kind).toBe("cancelled");
    expect(milliseconds).toBeLessThan(100);
  }
  expect(result.check).toMatchObject({ goodRows: 1_200_000, badRows: 1, bad: [{ line: 1_200_002, record: "x,y" }] });
  expect(result.table).toMatchObject({ name: "a_file", rows: 1_200_000, origin: "csv" });
});

test("out of memory is an error, and the engine goes on", async ({ page }) => {
  test.setTimeout(90_000);
  await open(page);
  const { answer, state, tables } = await page.evaluate(async () => {
    const { engine, value } = window;
    value(await engine.openSample());
    const all = "a.played_on, a.seconds, a.listeners, a.station_id, b.track_id, b.station_id t, b.seconds s, b.listeners l";
    const answer = await engine.run(`create table huge as select ${all} from plays a join plays b on a.track_id = b.track_id`);
    return { answer, state: engine.getState(), tables: value(await engine.tables()).length };
  });
  expect(answer).toMatchObject({ ok: false, error: { code: "memory" } });
  expect(state.phase).toBe("ready");
  expect(tables).toBe(4);
});
