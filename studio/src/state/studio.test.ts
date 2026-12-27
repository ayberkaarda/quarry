import { expect, test, vi } from "vitest";
import { samples } from "../samples.ts";
import { documents, failure, FakeEngine, type FakeOptions } from "../testing/fake-engine.ts";
import { ResultRows } from "./rows.ts";
import { createStudio } from "./studio.ts";

function begin(options: FakeOptions = {}) {
  const engine = new FakeEngine({ latency: 0, ...options });
  const readPlan = vi.fn(() => Promise.resolve({ ok: true as const, value: documents.main }));
  const loadExample = vi.fn((file: string) => Promise.resolve(file === "there.json" ? "{}" : null));
  const studio = createStudio({ engine, samples, readPlan, loadExample });
  return { engine, studio, readPlan };
}
async function ready(options?: FakeOptions) {
  const all = begin(options);
  await all.studio.start();
  return all;
}

test("the page begins with the sample tables and the first query", async () => {
  const { studio } = await ready();
  const { tables, text, run } = studio.getState();
  expect(tables).toHaveLength(4);
  expect(text).toBe(samples[0]?.sql);
  expect(run.is).toBe("none");
});

test("an engine that cannot be loaded is a problem and no crash", async () => {
  const { studio } = await ready({ broken: true });
  expect(studio.getState()).toMatchObject({ tables: null, engine: { phase: "failed" } });
  await studio.run();
  expect(studio.getState().run.is).toBe("none");
});

test("a query runs five times, and only the first run gives rows", async () => {
  const { studio, engine } = await ready();
  await studio.run();
  const { run } = studio.getState();
  if (run.is !== "finished") throw new Error(run.is);
  expect(run.finished.measurement?.runs).toBe(5);
  expect(run.finished.rows?.row(0)?.[0]).toBe("voice");
  expect(engine.asked.map(({ options }) => options.withRows ?? true)).toEqual([true, false, false, false, false]);
});

test("a statement that changes tables runs once", async () => {
  const { studio, engine } = await ready();
  studio.edit("CREATE TABLE small AS SELECT 1 AS a");
  await studio.run();
  expect(engine.asked).toHaveLength(1);
  expect(studio.getState().tables).toHaveLength(5);
  studio.edit("SELECT 1; CREATE TABLE other AS SELECT 1 AS a");
  await studio.run();
  expect(engine.asked).toHaveLength(2);
});

test("a condition that no row fulfils is found, with the value that was meant", async () => {
  const { studio } = await ready();
  studio.edit(documents.noRows.query);
  await studio.run();
  const { run } = studio.getState();
  expect(run).toMatchObject({ is: "finished", nothing: { table: "stations", column: "region", value: "Cost", closest: "Coast" } });
  if (run.is === "finished" && run.nothing?.where) {
    const { begin: from, end } = run.nothing.where;
    expect(documents.noRows.query.slice(from, end)).toContain("'Cost'");
  }
});

test("an error stays until the next run, and its way out runs", async () => {
  const { studio } = await ready();
  const text = studio.getState().text.replace("k.instrument", "k.instrment");
  studio.edit(text);
  await studio.run();
  const { run } = studio.getState();
  if (run.is !== "failed" || !run.error.where || !run.error.replacement) throw new Error(run.is);
  await studio.replace(text, run.error.where.begin, run.error.where.end, run.error.replacement);
  expect(studio.getState()).toMatchObject({ run: { is: "finished" }, sample: null });
});

test("a run can be cancelled", async () => {
  const { studio } = await ready();
  studio.choose("pairs");
  const run = studio.run();
  await vi.waitFor(() => {
    expect(studio.getState().run).toMatchObject({ is: "running", plan: { measured: null } });
  });
  await studio.cancel();
  await run;
  expect(studio.getState().run).toMatchObject({ is: "cancelled", outcome: { kind: "cancelled" } });
});

test("another order is measured once and then only shown", async () => {
  const { studio, engine } = await ready();
  await studio.run();
  engine.asked.length = 0;
  await studio.force("((p s) t)");
  expect(studio.getState()).toMatchObject({ comparing: "((p s) t)", forced: [{ answer: { ok: true, value: { runs: 5 } } }] });
  expect(engine.asked.every(({ options }) => options.joinOrders?.[0] === "((p s) t)")).toBe(true);
  const asked = engine.asked.length;
  await studio.force("((p s) t)");
  expect(engine.asked).toHaveLength(asked);
});

test("too little memory is told with its numbers", async () => {
  const { studio } = await ready();
  studio.setBudget(64 * 1024);
  await studio.run();
  expect(studio.getState().run).toMatchObject({ is: "failed", error: { code: "memory", memory: { step: "JOIN" } } });
});

test("a plan from a file is opened, and a missing one is told", async () => {
  const { studio, readPlan } = await ready();
  await studio.openExample({ file: "there.json" });
  expect(readPlan).toHaveBeenCalledWith("{}");
  expect(studio.getState().file).toMatchObject({ name: "there.json", example: true });
  studio.closeFile();
  await studio.openExample({ file: "missing.json" });
  expect(studio.getState()).toMatchObject({ file: null, fileError: { code: "file" } });
  readPlan.mockResolvedValueOnce({ ok: false, error: failure("damaged", "x") } as never);
  await studio.openFile(new File(["x"], "x.json"));
  expect(studio.getState().fileError?.code).toBe("damaged");
});

test("a CSV file goes from its types over the rows that do not fit to a table", async () => {
  const { studio } = await ready();
  await studio.csv.open(new File(["x"], "bad.csv"));
  studio.csv.setType(1, "BIGINT");
  studio.csv.setTable("wanted");
  expect(studio.getState().csv).toMatchObject({ is: "types", table: "wanted" });
  await studio.csv.load();
  expect(studio.getState().csv).toMatchObject({ is: "bad", check: { badRows: 4 } });
  studio.csv.back();
  expect(studio.getState().csv).toMatchObject({ is: "types", table: "wanted", columns: { 1: { type: "BIGINT" } } });
  await studio.csv.load();
  await studio.csv.loadGood();
  expect(studio.getState().csv).toMatchObject({ is: "loaded", table: { name: "wanted" } });
  expect(studio.getState().tables).toHaveLength(5);
  await studio.csv.close();
  expect(studio.getState().csv).toBeNull();
});

test("a CSV file that cannot be read, and a name that is none", async () => {
  const { studio } = await ready();
  await studio.csv.open(new File([], "empty.csv"));
  expect(studio.getState().csv).toMatchObject({ is: "failed" });
  await studio.csv.open(new File(["x"], "good.csv"));
  studio.csv.setTable("two words");
  await studio.csv.load();
  expect(studio.getState().csv).toMatchObject({ is: "types", error: { code: "binding" } });
});

test("only the pages of a result that somebody looks at are kept", async () => {
  const engine = new FakeEngine({ latency: 0 });
  await engine.info();
  await engine.openSample();
  const answer = await engine.run("SELECT * FROM plays WHERE listeners >= 1000");
  if (!answer.ok || !answer.value.result) throw new Error("no result");
  const rows = new ResultRows(engine, answer.value.result);
  const ask = vi.spyOn(engine, "rows");
  await rows.begin();
  expect(rows.row(0)).toHaveLength(6);
  expect(rows.row(200)).toBeUndefined();
  rows.want(150, 250);
  rows.want(150, 250);
  await vi.waitFor(() => {
    expect(rows.row(249)).toBeDefined();
  });
  expect(ask).toHaveBeenCalledTimes(2);
  for (let page = 2; page < 40; page += 1) {
    rows.want(page * 200, page * 200 + 1);
    await vi.waitFor(() => {
      expect(rows.row(page * 200)).toBeDefined();
    });
  }
  expect(rows.row(0)).toBeUndefined();
});
