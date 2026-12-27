// @vitest-environment node
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { gzipSync } from "node:zlib";
import { beforeAll, beforeEach, describe, expect, test } from "vitest";
import type { Step } from "../plan/types.ts";
import type { Core } from "./core.ts";
import { sampleQueries } from "./sample.ts";
import { engineFolder, errorOf, startCore, valueOf } from "./testing.ts";

let core: Core;
beforeAll(async () => {
  core = await startCore();
});
beforeEach(() => {
  core.isCancelled = () => false;
});

/** The part of a text that a place means. */
const part = (text: string, place: { begin: number; end: number } | null) => place && text.slice(place.begin, place.end);

async function draftOf(text: string | Uint8Array<ArrayBuffer>, name = "some file.csv") {
  const id = valueOf(await core.addCsv(new File([text], name), () => true));
  return valueOf(core.inspectCsv(id));
}

describe("the sample", () => {
  test("has four tables and a first result within a second", () => {
    const begin = performance.now();
    const tables = valueOf(core.openSample());
    const first = sampleQueries[0];
    if (!first) throw new Error("there is no query");
    const { result } = valueOf(core.run(first.sql));
    expect(performance.now() - begin).toBeLessThan(1000);
    expect(tables.map(({ name, rows, origin }) => [name, rows, origin])).toEqual([
      ["credits", expect.any(Number), "sample"],
      ["plays", 600_000, "sample"],
      ["stations", 40, "sample"],
      ["tracks", 30_000, "sample"],
    ]);
    expect(result?.rowCount).toBe(5);
  });

  test("a script that fails says what it has done", () => {
    const answer = core.run("create table early as select 1 a; select 1 / 0");
    if (answer.ok) throw new Error("an error was expected");
    expect(answer.error.code).toBe("division by zero");
    expect(answer.done).toMatchObject({ statements: 1, messages: ["table early created with 1 rows"] });
    expect(answer.done.tables).toEqual(valueOf(core.tables()));
    expect(answer.done.tables.map(({ name }) => name)).toContain("early");
    valueOf(core.dropTable("early"));
  });

  test("EXPLAIN has the plan of its query", () => {
    const { explained, plan, result, statements } = valueOf(core.run("select 1; explain select * from stations limit 3"));
    expect({ explained, statements, measured: plan?.measured }).toEqual({ explained: true, statements: 2, measured: null });
    expect(plan?.steps[0]?.limit).toEqual({ rows: 3, offset: 0 });
    expect(result?.columns.map(({ name }) => name)).toEqual(["plan", "estimated_rows"]);
  });

  test("has the same rows as natively", () => {
    const { result } = valueOf(core.run("select * from tracks order by track_id limit 2"));
    expect(valueOf(core.rows(result?.id ?? 0, 0, 2))).toEqual([
      ["1", "Slow Ferry", "electronic", "2000"],
      ["2", "Glass Parade", "soul", "2017"],
    ]);
  });

  /** The rows that went into the joins and came out: the work of an order of joins, the same in every run. */
  const joinedRows = (steps: Step[]) =>
    steps
      .filter(({ operation }) => operation.includes("join"))
      .reduce((sum, { actual }) => sum + (actual ? actual.rows + actual.inputRows.reduce((a, b) => a + b, 0) : 0), 0);
  const slowest = (steps: Step[]) => Math.max(...steps.map(({ qError }) => qError ?? 1));
  test.each(sampleQueries.filter(({ shows }) => shows !== "long run"))("$id runs and shows $shows", ({ sql, shows }) => {
    const { plan, result } = valueOf(core.run(sql));
    if (!plan || !result) throw new Error("rows and a plan were expected");
    expect(result.rowCount).toBeGreaterThan(0);
    if (shows === "wrong estimate") expect(slowest(plan.steps)).toBeGreaterThan(10);
    if (shows === "first look") expect(slowest(plan.steps)).toBeLessThan(1.5);
    if (shows === "large result") expect(result.rowCount).toBeGreaterThan(400_000);
    if (shows === "rewrites")
      expect(plan.decisions.rules.filter(({ changes }) => changes.length > 0).length).toBeGreaterThanOrEqual(5);
    if (shows === "slow as written") {
      const written = valueOf(core.run(sql, { disabledRules: ["join-order"], withRows: false }));
      expect(written.result).toBeNull();
      expect(joinedRows(written.plan?.steps ?? [])).toBeGreaterThan(3 * joinedRows(plan.steps));
    }
  });
});

describe("queries", () => {
  test("places count UTF-16 units", () => {
    const text = "select 'ğ€😀' as \"😀\",\n nothing from tracks";
    const { where } = errorOf(core.run(text));
    expect(part(text, where)).toBe("nothing");
    expect(where?.line).toBe(2);

    const good = "select 'ğ€😀' as \"😀\", t.title from tracks t where t.genre = 'ğ' and t.track_id > 5";
    const plan = valueOf(core.prepare(good));
    expect(plan.measured).toBeNull();
    expect(plan.query).toBe(good);
    expect(plan.syntax.filter(({ kind }) => kind === "column").map(({ where }) => part(good, where))).toEqual([
      "t.title",
      "t.genre",
      "t.track_id",
    ]);
    const filter = plan.decisions.written.find(({ operation }) => operation === "filter");
    expect(filter?.places.map((place) => part(good, place))).toEqual(["t.genre = 'ğ'", "t.track_id > 5"]);
  });

  test("rows come in pieces, as text", () => {
    const { result } = valueOf(core.run("select track_id, title from tracks order by track_id"));
    if (!result) throw new Error("rows were expected");
    expect(valueOf(core.rows(result.id, 0, 1_000_000))).toHaveLength(10_000);
    expect(valueOf(core.rows(result.id, 29_998, 10)).map(([id]) => id)).toEqual(["29999", "30000"]);
    expect(valueOf(core.rows(result.id, 40_000, 10))).toEqual([]);
    core.freeResult(result.id);
    expect(errorOf(core.rows(result.id, 0, 1)).message).toMatch(/not there any more/);
  });

  test("another order of joins and rules that are off", () => {
    const text = "select count(*) from plays p join tracks t on p.track_id = t.track_id join stations s on p.station_id = s.station_id";
    const orders = valueOf(core.prepare(text)).decisions.joins[0]?.orders ?? [];
    const other = orders.find(({ chosen }) => !chosen);
    if (!other) throw new Error("another order was expected");
    const plan = valueOf(core.prepare(text, { joinOrders: [other.order] }));
    expect(plan.decisions.joins[0]?.orders.find(({ chosen }) => chosen)?.order).toBe(other.order);
    expect(valueOf(core.prepare(text, { disabledRules: ["join-order"] })).settings.disabledRules).toEqual(["join-order"]);
  });

  test("an unknown name comes with the closest one", () => {
    const { code, hint, replacement } = errorOf(core.run("select titel from tracks"));
    expect({ code, hint, replacement }).toEqual({ code: "binding", hint: "did you mean title?", replacement: "title" });
  });

  test("a memory limit that is too small says what was needed", () => {
    const text = "select musician, count(*) from credits group by musician";
    const { code, memory } = errorOf(core.run(text, { memoryLimit: 10_000 }));
    expect(code).toBe("memory");
    expect(memory).toMatchObject({ step: "GROUP BY", limitBytes: 10_000 });
    expect(memory?.neededBytes).toBeGreaterThan(memory?.availableBytes ?? Infinity);
    expect(valueOf(core.run(text, { memoryLimit: 64 * 1024 * 1024 })).plan?.measured?.memoryLimit).toBe(67_108_864);
  });

  test("a statement that fails leaves what the ones before it did", () => {
    expect(errorOf(core.run("create table one as select 1 x; select 1 / 0")).code).toBe("division by zero");
    expect(valueOf(core.tables()).find(({ name }) => name === "one")?.origin).toBe("query");
    valueOf(core.dropTable("one"));
  });
});

test("the engine is small enough to be loaded with the page", () => {
  const files = ["quarry.wasm", "quarry.mjs"].map((file) => gzipSync(readFileSync(join(engineFolder, file))).length);
  expect(files.reduce((sum, size) => sum + size)).toBeLessThan(3 * 1024 * 1024);
});

describe("out of memory", () => {
  test("is an error, and the engine goes on", () => {
    // About 3 GB of rows, more than the engine can ever have.
    const text =
      "create table huge as select a.played_on, a.seconds, a.listeners, b.track_id, b.station_id, b.seconds s, b.listeners l " +
      "from plays a join plays b on a.track_id = b.track_id";
    const { code, message, memory } = errorOf(core.run(text));
    expect({ code, message, memory }).toEqual({ code: "memory", message: "no memory", memory: null });
    expect(valueOf(core.tables()).map(({ name }) => name)).toEqual(["credits", "plays", "stations", "tracks"]);
    expect(valueOf(core.run("select count(*) from plays")).result?.rowCount).toBe(1);
  }, 60_000);

  test("is an error for a file that has no room", async () => {
    for (const size of [2 ** 31 - 1, 2 ** 40]) {
      const file = { name: "large.csv", size } as File;
      expect(errorOf(await core.addCsv(file, () => true)).code).toBe("memory");
    }
  });
});

describe("cancel", () => {
  test("stops within 100 ms and leaves the tables", () => {
    const long = sampleQueries.find(({ shows }) => shows === "long run");
    if (!long) throw new Error("there is no long query");
    for (const wait of [30, 150, 400]) {
      const begin = performance.now();
      core.isCancelled = () => performance.now() - begin > wait;
      expect(errorOf(core.run(long.sql)).code).toBe("cancelled");
      expect(performance.now() - begin).toBeLessThan(wait + 100);
    }
    core.isCancelled = () => false;
    expect(valueOf(core.tables())).toHaveLength(4);
  });
});

describe("CSV files", () => {
  test("are looked at, checked and kept", async () => {
    const draft = await draftOf("day;amount;note\n2026-01-01;1.50;ğ\n2026-01-02;x;b\n2026-01-03;2.25;\n");
    expect(draft).toMatchObject({ fileName: "some file.csv", delimiter: ";", header: true, tableName: "some_file" });
    expect(draft.columns.map(({ type }) => type)).toEqual(["DATE", "VARCHAR", "VARCHAR"]);
    expect(draft.preview[0]).toEqual(["2026-01-01", "1.50", "ğ"]);
    expect(draft.preview[2]).toEqual(["2026-01-03", "2.25", null]);

    const columns = draft.columns.map((column) => (column.name === "amount" ? { ...column, type: "DECIMAL(9,2)" } : column));
    const check = valueOf(core.checkCsv(draft.id, columns));
    expect(check).toMatchObject({ goodRows: 2, badRows: 1 });
    expect(check.bad).toMatchObject([{ line: 3, column: "amount", expected: "DECIMAL(9,2)", value: "x", record: "2026-01-02;x;b" }]);

    const tables = valueOf(core.keepCsv(draft.id, "days"));
    expect(tables.find(({ name }) => name === "days")).toEqual({ name: "days", rows: 2, columns, origin: "csv" });
    expect(valueOf(core.storage("days")).map(({ column, nulls }) => [column, nulls])).toEqual([
      ["day", 0],
      ["amount", 0],
      ["note", 1],
    ]);
    valueOf(core.dropTable("days"));
  });

  test("tell how far they are, and can be cancelled", async () => {
    const line = "1234,some text,2026-01-01\n";
    const draft = await draftOf("a,b,c\n" + line.repeat(400_000), "long.csv");
    const shares: number[] = [];
    core.onShare = (share) => shares.push(share);
    expect(valueOf(core.checkCsv(draft.id, draft.columns)).goodRows).toBe(400_000);
    expect(shares.length).toBeGreaterThan(100);
    expect(Math.max(...shares)).toBeLessThanOrEqual(1);
    expect(shares.toSorted((a, b) => a - b)).toEqual(shares);

    const begin = performance.now();
    core.isCancelled = () => performance.now() - begin > 40;
    expect(errorOf(core.checkCsv(draft.id, draft.columns)).code).toBe("cancelled");
    core.dropCsv(draft.id);
    const file = new File([line.repeat(400_000)], "long.csv");
    expect(errorOf(await core.addCsv(file, (share) => share < 0.5)).code).toBe("cancelled");
  });

  test("that cannot be used give errors", async () => {
    const id = valueOf(await core.addCsv(new File([""], "empty.csv"), () => true));
    expect(errorOf(core.inspectCsv(id))).toMatchObject({ code: "damaged", message: "the CSV file is empty" });
    expect(errorOf(core.inspectCsv(id, { delimiter: "ğ" })).code).toBe("binding");
    const gone = Object.assign(new File(["a,b"], "gone.csv"), {
      slice: () => ({ arrayBuffer: () => Promise.reject(new Error("moved")) }),
    });
    expect(errorOf(await core.addCsv(gone, () => true)).code).toBe("file");
  });
});
