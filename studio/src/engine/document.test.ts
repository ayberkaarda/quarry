// @vitest-environment node
import { beforeAll, expect, test } from "vitest";
import planSchema from "../../../schema/plan.schema.json";
import type { PlanDocument } from "../plan/types.ts";
import { largestDocument, mostLines, mostNodes, mostSteps, readPlanDocument } from "./document.ts";
import { knownKeywords } from "./schema.ts";
import { errorOf, startCore, valueOf } from "./testing.ts";

const query = "explain (analyze, format json) select 'ğ😀' as g, sum(b.x) from t a join t b on a.x = b.x where a.x > 1 group by 1";
/** As the engine writes it. */
let text = "";
beforeAll(async () => {
  const core = await startCore();
  const { result } = valueOf(core.run(`create table t as select 1 x union all select 2; ${query}`));
  text = valueOf(core.rows(result?.id ?? 0, 0, 1))[0]?.[0] ?? "";
});

/** The document after a change, as it would be read from a file. */
async function changed(change: (document: PlanDocument) => void): Promise<string> {
  const document = JSON.parse(text) as PlanDocument;
  change(document);
  return errorOf(await readPlanDocument(JSON.stringify(document))).message;
}

test("a plan is read from a text and from a file", async () => {
  const plan = valueOf(await readPlanDocument(text));
  expect(plan.measured?.pipelines.length).toBeGreaterThan(0);
  const join = plan.steps.find(({ operation }) => operation.includes("join"));
  expect(join?.places.map(({ begin, end }) => plan.query.slice(begin, end))).toEqual(["a.x", "b.x"]);

  const units = Uint16Array.from({ length: text.length }, (_, index) => text.charCodeAt(index));
  const inUtf16 = new Uint8Array(new Uint16Array([0xfeff, ...units]).buffer);
  for (const bytes of [text, "\ufeff" + text + "\r\n", inUtf16])
    expect(valueOf(await readPlanDocument(new File([bytes], "plan.json")))).toEqual(plan);
});

test("what is no plan is explained", async () => {
  const message = async (source: File | string) => errorOf(await readPlanDocument(source)).message;
  expect(await message("SELECT 1")).toBe("the file is no JSON");
  expect(await message("[1]")).toBe("the file has no plan");
  expect(await message("null")).toBe("the file has no plan");
  expect(await message(new File([new Uint8Array([0xc3, 0x28])], "x"))).toBe("the file is no text");
  expect(await message(new File([new Uint8Array(largestDocument + 1)], "x"))).toBe("the file is larger than 16 MB");
  expect(await message(text.replace(/"version":\d+/, '"version":2'))).toMatch(/has version 2, and this page reads/);
  expect(await message("[".repeat(1_000_000) + "]".repeat(1_000_000))).toMatch(/no JSON|no plan/);
});

test("every part of a plan is checked", async () => {
  expect(await changed((plan) => Reflect.deleteProperty(plan.steps[0] ?? {}, "text"))).toMatch(/steps\[0\]\.text is missing/);
  expect(await changed((plan) => Object.assign(plan, { extra: 1 }))).toMatch(/extra is unknown/);
  expect(await changed((plan) => Object.assign(plan.steps[0] ?? {}, { depth: -1 }))).toMatch(/depth is too small/);
  expect(await changed((plan) => Object.assign(plan.decisions, { milliseconds: "1" }))).toMatch(/milliseconds is no number/);
  expect(await changed((plan) => Object.assign(plan.settings, { statistics: "guess" }))).toMatch(/no known word/);
  expect(await changed((plan) => Object.assign(plan.measured ?? {}, { threads: 1.5 }))).toMatch(/threads is no integer/);
  expect(await changed((plan) => (plan.steps = []))).toMatch(/there is no step/);
  expect(await changed((plan) => Object.assign(plan.steps[1] ?? {}, { depth: 5 }))).toMatch(/make no tree/);
  expect(await changed((plan) => Object.assign(plan.steps[1] ?? {}, { parent: 1 }))).toMatch(/wrong number or parent/);
  const wrongPipeline = /does not fit the steps, the threads or the time/;
  type Pipelines = NonNullable<PlanDocument["measured"]>["pipelines"];
  const changedPipeline = (change: (pipeline: Pipelines[number]) => unknown) =>
    changed((plan) => {
      const pipeline = plan.measured?.pipelines.find(({ slices }) => slices.length > 0);
      if (pipeline) change(pipeline);
    });
  expect(await changedPipeline(({ steps }) => steps.push(99))).toMatch(wrongPipeline);
  const backwards = (pipeline: Pipelines[number]) => Object.assign(pipeline, { begin: pipeline.end + 1, slices: [] });
  expect(await changedPipeline(backwards)).toMatch(wrongPipeline);
  expect(await changedPipeline((pipeline) => (pipeline.end = 1e9))).toMatch(wrongPipeline);
  expect(await changedPipeline((pipeline) => (pipeline.workers = 2))).toMatch(wrongPipeline);
  for (const key of ["worker", "firstMorsel", "morsels", "end"] as const)
    expect(await changedPipeline(({ slices }) => slices.map((slice) => (slice[key] = 1e9)))).toMatch(wrongPipeline);
  expect(
    await changedPipeline((pipeline) => {
      const [slice] = pipeline.slices;
      if (slice) pipeline.slices = Array.from({ length: 129 }, () => slice);
    }),
  ).toMatch(wrongPipeline);
  expect(await changed((plan) => Object.assign(plan.syntax[0]?.where ?? {}, { end: 9_999 }))).toMatch(/outside of the query/);

  const first = (change: object) => changed((plan) => Object.assign(plan.steps[0]?.actual ?? {}, change));
  expect(await first({ inputRows: [] })).toMatch(/other input rows/);
  expect(await first({ workers: 2 })).toMatch(/more workers than there are threads/);
  for (const [partitions, spilledPartitions] of [[1, 2], [0, 0]])
    expect(await first({ memory: { peakBytes: 1, spilledBytes: 1, partitions, spilledPartitions } })).toMatch(/more parts/);
  expect(await changed((plan) => (plan.measured = null))).toMatch(/was measured and the query not/);
  expect(await changed((plan) => Object.assign(plan.steps[0] ?? {}, { actual: null }))).toMatch(/or the other way round/);
  const many = (plan: PlanDocument) => {
    const [first, second] = plan.steps;
    if (!first || !second) return;
    plan.steps = [first, ...Array.from({ length: mostSteps }, (_, index) => ({ ...second, id: index + 1 }))];
  };
  expect(await changed(many)).toMatch(/more than 2,000 steps/);
  const infinite = text.replace(/"milliseconds":[\d.e-]+/, '"milliseconds":1e999');
  expect(errorOf(await readPlanDocument(infinite)).message).toMatch(/milliseconds is no number/);
});

test("numbers that the page draws are small enough", async () => {
  for (const threads of [1025, 3e6, 5e9])
    expect(await changed((plan) => Object.assign(plan.measured ?? {}, { threads }))).toMatch(/threads is too large/);
  const lines = "\n".repeat(3);
  const moved = (line: number) =>
    changed((plan) => {
      plan.query = lines + plan.query;
      for (const { where } of plan.syntax) Object.assign(where, { begin: where.begin + 3, end: where.end + 3, line });
      for (const all of [plan.steps, plan.decisions.written, ...plan.decisions.rules.flatMap(({ before, after }) => [before ?? [], after ?? []])])
        for (const step of all) step.places = [];
      for (const { changes } of plan.decisions.rules) for (const change of changes) change.where = null;
    }).catch(() => "fine");
  expect(await moved(4)).toBe("fine");
  for (const line of [1, 3, 5, 2e8]) expect(await moved(line)).toMatch(/is not on line/);
  expect(await changed((plan) => (plan.query += "\n".repeat(mostLines)))).toMatch(/more than 10,000 lines/);
  expect(await changed((plan) => (plan.query += " ".repeat(1024 * 1024)))).toMatch(/more than 1,048,576 characters/);
  const [node] = (JSON.parse(text) as PlanDocument).syntax;
  const nodes = Array.from({ length: mostNodes }, () => ({ ...node, depth: 1 }));
  expect(await changed((plan) => Object.assign(plan, { syntax: [...plan.syntax, ...nodes] }))).toMatch(/more than 20,000 parts/);
});

test("a plan of a very long query is too large and not damaged", async () => {
  const core = await startCore();
  const numbers = Array.from({ length: 25_000 }, (_, index) => index);
  for (const [query, reason] of [
    [`select 1 x where 1 in (${numbers.join(", ")})`, /too large to be shown: it has more than 20,000 parts/],
    [`select 1 x${"\n".repeat(12_000)}`, /too large to be shown: it has more than 10,000 lines/],
  ] as const) {
    const error = errorOf(await readPlanDocument(JSON.stringify(valueOf(core.prepare(query)))));
    expect(error.code).toBe("file");
    expect(error.message).toMatch(reason);
  }
});

test("times have few digits", async () => {
  for (const milliseconds of [1e11, 1e300])
    expect(await changed((plan) => Object.assign(plan.measured ?? {}, { milliseconds }))).toMatch(/milliseconds is too large/);
  expect(await changed((plan) => Object.assign(plan.steps[0]?.actual ?? {}, { milliseconds: 1e300 }))).toMatch(/is too large/);
});

test("names like __proto__ are nothing special", async () => {
  const problem = errorOf(await readPlanDocument(text.replace("{", '{"__proto__":{"x":1},')));
  expect(problem.message).toMatch(/__proto__ is unknown/);
});

test("the schema has no keyword that is not checked", () => {
  const visit = (schema: Record<string, unknown>) => {
    for (const [key, value] of Object.entries(schema)) {
      expect(knownKeywords).toContain(key);
      if (key === "properties" || key === "$defs") Object.values(value as object).forEach(visit);
      else if (key === "items") visit(value as Record<string, unknown>);
      else if (key === "anyOf") (value as Record<string, unknown>[]).forEach(visit);
    }
  };
  visit(planSchema);
});
