import { expect, test } from "vitest";
import { documents, stepDocuments } from "../testing/fake-engine.ts";
import { below, conjuncts, createModel, joinParts, nameOfPart, offBy, originOf, readLimit, readScan, size, spineOf } from "./model.ts";
import { withinLines, withoutExplain } from "./normalise.ts";
import type { PlanDocument } from "./types.ts";

const main = createModel(documents.main);

test("small steps belong to the block below them, and no time is lost", () => {
  expect(spineOf(main.root).map((block) => block.kind)).toEqual(["top", "aggregate", "join", "join", "join", "scan"]);
  const steps = documents.main.steps.reduce((all, step) => all + (step.actual?.milliseconds ?? 0), 0);
  expect(main.blocks.reduce((all, block) => all + block.milliseconds, 0)).toBeCloseTo(steps, 6);
  expect(main.byStep.size).toBe(documents.main.steps.length);
  expect(size(main.root)).toBe(main.blocks.length);
});

test("an estimate is wrong where the error begins, and above it the error is inherited", () => {
  const joins = main.blocks.filter((block) => block.kind === "join");
  const wrong = joins.filter((block) => block.mark === "own");
  expect(wrong).toHaveLength(1);
  expect(joins.filter((block) => block.mark === "inherited")).toHaveLength(2);
  for (const block of joins) expect(originOf(block)).toBe(wrong[0]);
  expect(offBy(wrong[0] ?? main.root)).toBeGreaterThan(18);
  expect(main.slowest).toBe(wrong[0]);
});

test("a plan that has not run has no marks and no slowest step", () => {
  const plan: PlanDocument = {
    ...documents.main,
    measured: null,
    steps: documents.main.steps.map((step) => ({ ...step, actual: null, qError: null })),
  };
  const model = createModel(plan);
  expect(model.ran).toBe(false);
  expect(model.slowest).toBeNull();
  expect(model.blocks.every((block) => block.mark === "fine" && block.came === null)).toBe(true);
});

test("the parts of a large plan have the names that the query gives them", () => {
  const large = createModel(documents.large);
  const union = large.blocks.find((block) => block.kind === "union");
  expect(documents.large.steps.length).toBeGreaterThan(60);
  expect(union?.sides.map(nameOfPart)).toEqual(["Coast", "Valley", "Plain", "Hills", "Islands"]);
  expect(below(large.root)).toHaveLength(large.blocks.length);
});

test("texts of steps are read", () => {
  const { main: plan } = documents;
  expect(readScan("scan plays AS p: p.track_id, p.seconds", plan)).toEqual({ table: "plays", columns: ["p.track_id", "p.seconds"] });
  expect(readScan("scan other", plan)).toEqual({ table: "other", columns: [] });
  expect(readScan("scan other AS o: a", plan)).toEqual({ table: "other", columns: ["a"] });
  expect(readLimit("limit 10 offset 5")).toEqual({ rows: 10, offset: 5 });
  expect(readLimit("limit 0")).toEqual({ rows: 0, offset: 0 });
  expect(readLimit("no limit offset 5")).toEqual({ rows: null, offset: 5 });
  const join = main.blocks.find((block) => block.kind === "join");
  expect(join && joinParts(join).key).toBe("track_id");
});

test("a table can have a name that looks like the text of a scan", () => {
  const name = "a: b AS c";
  const plan = stepDocuments["limit, not reached"];
  const steps = plan.steps.map((step) =>
    step.table ? { ...step, table: { name, alias: name }, text: step.text.replace("stations", name) } : step,
  );
  const model = createModel({ ...plan, steps });
  expect(model.blocks.map((block) => block.table)).toEqual([null, name]);
  const [scan] = steps.filter((step) => step.table);
  expect(readScan(scan?.text ?? "", { ...plan, steps })).toEqual({ table: name, columns: ["station_id", "name", "region"] });
});

test("no line of a plan is behind the end of the query", () => {
  const far = (line: number) => ({
    ...documents.main,
    steps: documents.main.steps.map((step) => ({ ...step, places: step.places.map((place) => ({ ...place, line })) })),
  });
  const lines = (line: number) => new Set(withinLines(far(line), 16).steps.flatMap((step) => step.places.map((place) => place.line)));
  expect([...lines(200_000_000)]).toEqual([16]);
  expect([...lines(-3)]).toEqual([1]);
  expect([...lines(7)]).toEqual([7]);
});

test("conditions are split at AND, but not inside of quotes, parentheses and BETWEEN", () => {
  expect(conjuncts("a = 1 AND b = 'x AND y' AND (c OR (d AND e))")).toEqual(["a = 1", "b = 'x AND y'", "c OR (d AND e)"]);
  expect(conjuncts("a BETWEEN 1 AND 2 AND b")).toEqual(["a BETWEEN 1 AND 2", "b"]);
});

test("the places of a plan from the command line are those of the query without EXPLAIN", () => {
  const before = "EXPLAIN (ANALYZE, FORMAT JSON)\n";
  const moved = ({ begin, end, line }: { begin: number; end: number; line: number }) => ({
    begin: begin + before.length,
    end: end + before.length,
    line: line + 1,
  });
  const plan = withoutExplain({
    ...documents.main,
    query: before + documents.main.query,
    steps: documents.main.steps.map((step) => ({ ...step, places: step.places.map(moved) })),
  });
  expect(plan.query).toBe(documents.main.query);
  expect(plan.steps).toEqual(documents.main.steps);
  expect(withoutExplain(documents.main)).toBe(documents.main);
});
