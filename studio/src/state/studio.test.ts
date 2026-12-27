import { expect, test, vi } from "vitest";
import { samples } from "../samples.ts";
import { documents, failure, FakeEngine, type FakeOptions } from "../testing/fake-engine.ts";
import { ResultRows } from "./rows.ts";
import { createStudio, mostValues, placeNow } from "./studio.ts";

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
  await studio.replace(text, run.error.where, run.error.replacement);
  expect(studio.getState()).toMatchObject({ run: { is: "finished" }, sample: null });
});

test("the way out of an error keeps what was written since", async () => {
  const { studio } = await ready();
  const text = studio.getState().text.replace("k.instrument", "k.instrment");
  studio.edit(text);
  await studio.run();
  const { run } = studio.getState();
  if (run.is !== "failed" || !run.error.where) throw new Error(run.is);
  const where = run.error.where;
  studio.edit(`-- mine\n${text}\n-- and more`);
  await studio.replace(text, where, "instrument");
  expect(studio.getState().text).toBe(`-- mine\n${text}\n-- and more`);
  studio.edit(`${text}\n-- and more`);
  await studio.replace(text, where, "instrument");
  expect(studio.getState().text).toBe(`${text.replace("instrment", "instrument")}\n-- and more`);
  studio.edit("SELECT 1 AS my_new_work");
  await studio.replace(text, where, "instrument");
  expect(studio.getState().text).toBe("SELECT 1 AS my_new_work");
});

test("a part of a text is found again as long as it is the same one", () => {
  const before = "SELECT nme\nFROM stations";
  const place = { begin: 7, end: 10, line: 1 };
  expect(placeNow(before, before, place)).toEqual(place);
  expect(placeNow(before, `${before} WHERE 1 = 1`, place)).toEqual(place);
  expect(placeNow(before, `-- all\n${before}`, place)).toEqual({ begin: 14, end: 17, line: 2 });
  expect(placeNow(before, "SELECT nmes\nFROM stations", place)).toBeNull();
  expect(placeNow(before, "SELECT name\nFROM stations", place)).toBeNull();
  expect(placeNow(before, "SELECT", place)).toBeNull();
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
  expect(studio.getState().run).toMatchObject({
    is: "cancelled",
    outcome: { kind: "cancelled", milliseconds: 4.2 },
    done: { statements: 0, tablesChanged: false },
  });
  // The next run is not cancelled any more, so all of its repetitions run.
  studio.choose("instruments");
  await studio.run();
  expect(studio.getState().run).toMatchObject({ is: "finished", finished: { measurement: { runs: 5 } } });
});

test("cancelling between two repetitions ends all that would follow, and the result stays", async () => {
  const { studio, engine } = await ready({ latency: 5 });
  const run = studio.run();
  await vi.waitFor(
    () => {
      expect(engine.asked.length).toBeGreaterThan(1);
    },
    { interval: 1 },
  );
  const before = engine.asked.length;
  await studio.cancel();
  await run;
  expect(engine.asked.length).toBeLessThanOrEqual(before + 1);
  const { run: after } = studio.getState();
  if (after.is !== "finished") throw new Error(after.is);
  expect(after.finished.measurement?.runs).toBeLessThan(5);
  expect(after.finished.rows?.row(0)?.[0]).toBe("voice");
});

test("the time of a query is the one in the middle of an odd number of runs", async () => {
  const { studio } = await ready({ times: [90, 20, 70, 50, 60] });
  await studio.run();
  expect(studio.getState().run).toMatchObject({
    finished: { measurement: { runs: 5, milliseconds: 60, plan: { measured: { milliseconds: 60 } } } },
  });
  // Each run takes 300 ms, so there is no time for more than three of them.
  let clock = 0;
  const engine = new FakeEngine({ latency: 0, times: [310, 290, 300, 1, 1] });
  const readPlan = () => Promise.resolve({ ok: true as const, value: documents.main });
  const slow = createStudio({ engine, samples, readPlan, loadExample: () => Promise.resolve(null), now: () => clock });
  await slow.start();
  const run = engine.run.bind(engine);
  engine.run = (text, options) => {
    clock += 300;
    return run(text, options);
  };
  await slow.run();
  expect(slow.getState().run).toMatchObject({ finished: { measurement: { runs: 3, milliseconds: 300 } } });
});

test("what the statements before an error have done is told, and the tables are the new ones", async () => {
  const { studio } = await ready();
  studio.edit("CREATE TABLE kept AS SELECT 1 AS a; SELECT instrment FROM kept");
  const { studio: other } = await ready();
  other.edit("CREATE TABLE kept AS SELECT 1 AS a; SELECT count(*) FROM plays a JOIN plays b ON a.track_id = b.track_id");
  const run = other.run();
  await vi.waitFor(() => {
    expect(other.getState().engine.phase).toBe("busy");
  });
  await new Promise((done) => setTimeout(done, 5));
  await other.cancel();
  await run;
  expect(other.getState().run).toMatchObject({
    is: "cancelled",
    done: { statements: 1, messages: ["table kept created with 3 rows"], tablesChanged: true },
  });
  expect(other.getState().tables?.map((table) => table.name)).toContain("kept");
});

test("EXPLAIN shows a plan without times, and its text is no result of the query", async () => {
  const { studio, engine } = await ready();
  const { text } = studio.getState();
  studio.edit(`EXPLAIN ${text}`);
  await studio.run();
  expect(engine.asked).toHaveLength(1);
  expect(studio.getState().run).toMatchObject({
    is: "finished",
    finished: { measurement: null, explained: true, plan: { query: text, measured: null } },
  });
  studio.edit(`EXPLAIN ANALYZE ${text}`);
  await studio.run();
  expect(studio.getState().run).toMatchObject({ finished: { explained: true, measurement: { runs: 1 }, plan: { query: text } } });
});

test("no order is forced on statements that would change tables again", async () => {
  const { studio, engine } = await ready();
  studio.edit(`CREATE TABLE once AS SELECT 1 AS a; ${studio.getState().text}`);
  await studio.run();
  expect(studio.getState().run).toMatchObject({ finished: { repeatable: false, measurement: { runs: 1 } } });
  engine.asked.length = 0;
  await studio.force("((p s) t)");
  expect(engine.asked).toHaveLength(0);
  expect(studio.getState().forced).toEqual([]);
});

test("the values of a column are only counted if all of them were looked at", async () => {
  const { studio, engine } = await ready();
  const run = engine.run.bind(engine);
  const values = (count: number) => {
    engine.run = async (text, options) => {
      const answer = await run(text, options);
      if (!text.includes("SELECT DISTINCT") || !answer.ok || !answer.value.result) return answer;
      return { ...answer, value: { ...answer.value, result: { ...answer.value.result, rowCount: count } } };
    };
  };
  studio.edit(documents.noRows.query);
  values(mostValues);
  await studio.run();
  expect(studio.getState().run).toMatchObject({ nothing: { complete: true, closest: "Coast" } });
  values(mostValues + 1);
  await studio.run();
  expect(studio.getState().run).toMatchObject({ nothing: { complete: false, closest: null } });
  expect(engine.asked.at(-1)?.text).toContain(`LIMIT ${mostValues + 1}`);
});

test("a filter that a limit has kept from running let no row pass, and is not blamed", async () => {
  const steps = documents.noRows.steps.map((step) =>
    step.actual ? { ...step, actual: { ...step.actual, ending: "not run" as const } } : step,
  );
  const { studio } = await ready({ plan: { ...documents.noRows, steps } });
  studio.edit(documents.noRows.query);
  await studio.run();
  expect(studio.getState().run).toMatchObject({ is: "finished", nothing: null });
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

test("each file that is given up is dropped by the engine", async () => {
  const { studio, engine } = await ready();
  const cancel = vi.spyOn(engine, "cancel");
  await studio.csv.open(new File(["x"], "first.csv"));
  await studio.csv.open(new File(["x"], "bad.csv"));
  expect(engine.dropped).toEqual([1]);
  await studio.csv.load();
  expect(studio.getState().csv?.is).toBe("bad");
  await studio.csv.open(new File(["x"], "third.csv"));
  expect(engine.dropped).toEqual([1, 2]);
  expect(cancel).not.toHaveBeenCalled();
  await Promise.all([studio.csv.open(new File(["x"], "fourth.csv")), studio.csv.open(new File(["x"], "fifth.csv"))]);
  expect(studio.getState().csv).toMatchObject({ is: "types", draft: { fileName: "fifth.csv" } });
  expect(engine.drafts.size).toBe(1);
  await studio.csv.close();
  expect(engine.drafts.size).toBe(0);
});

test("a measurement of the columns that was cancelled can be asked for again", async () => {
  const { studio, engine } = await ready();
  const storage = engine.storage.bind(engine);
  engine.storage = () => Promise.resolve({ ok: false, error: failure("cancelled", "the request was cancelled") });
  await studio.csv.open(new File(["x"], "good.csv"));
  await studio.csv.load();
  expect(studio.getState().csv).toMatchObject({ is: "loaded", storage: { ok: false, error: { code: "cancelled" } } });
  engine.storage = storage;
  await studio.csv.measure();
  expect(studio.getState().csv).toMatchObject({ is: "loaded", storage: { ok: true } });
});

test("a table that was kept while somebody left the page is in the list", async () => {
  const { studio, engine } = await ready();
  await studio.csv.open(new File(["x"], "good.csv"));
  const keep = engine.keepCsv.bind(engine);
  let closed: Promise<void> | undefined;
  engine.keepCsv = (draft, name) => {
    closed = studio.csv.close();
    return keep(draft, name);
  };
  await studio.csv.load();
  await closed;
  expect(studio.getState().csv).toBeNull();
  expect(studio.getState().tables?.map((table) => table.name)).toContain("good");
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
