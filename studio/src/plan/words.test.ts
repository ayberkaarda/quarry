import { expect, test } from "vitest";
import { createTexts } from "../i18n/index.ts";
import { documents } from "../testing/fake-engine.ts";
import workers from "../testing/documents/file-8-workers.json" with { type: "json" };
import { createModel } from "./model.ts";
import { tableNames, renameTables } from "./names.ts";
import { withoutExplain } from "./normalise.ts";
import { flowsOf, ticks } from "./pipelines.ts";
import { logicalPlan, physicalPlan, ruleView, summaryOf, syntaxTree } from "./stages.ts";
import type { PlanDocument, RuleName } from "./types.ts";
import { capital, explain, groupsOf, headline, lead, spoken, title, verdict } from "./words.ts";

const texts = createTexts("en");
const turkish = createTexts("tr");
const main = createModel(documents.main);
const slowest = main.slowest ?? main.root;

const plain = (text: string) => text.replaceAll("\u00a0", " ");

test("the headline says what is worth knowing", () => {
  expect(plain(headline(main, texts))).toMatch(/^Half of [\d.]+ ms went into one join$/);
  expect(plain(headline(createModel(documents.large), texts))).toMatch(/^The same join, five times, took \d+ of \d+ ms$/);
});

test("the step to look at first is the one of the headline", () => {
  expect(lead(main, texts)).toBe(slowest);
  const large = createModel(documents.large);
  const other = large.blocks.find((block) => title(block, texts) === "Join credits") ?? large.root;
  other.milliseconds = (large.slowest?.milliseconds ?? 0) + 1;
  const model = { ...large, slowest: other };
  expect(title(lead(model, texts), texts)).toBe(groupsOf(model, texts)[0]?.name);
  expect(title(lead(model, texts), texts)).toBe("Join tracks");
});

test("a step is described by its table, its rows and its mark", () => {
  expect(title(slowest, texts)).toBe("Join tracks");
  expect(verdict(slowest, texts)).toMatch(/^19\.\d× too few expected$/);
  expect(spoken(slowest, texts)).toContain("Join tracks");
  expect(explain(slowest, texts)).toContain("track_id");
  expect(explain(slowest, turkish)).not.toBe(explain(slowest, texts));
  expect(groupsOf(main, texts)[0]?.name).toBe("Join tracks");
  expect(capital("içerik", turkish)).toBe("İçerik");
});

test("an order has the names of the tables", () => {
  const names = tableNames(documents.main);
  expect(renameTables("(k ⋈ ((p ⋈ t) ⋈ s))", names)).toBe("credits ⋈ ((plays ⋈ tracks) ⋈ stations)");
});

test("the pipelines of a run with eight workers", () => {
  const model = createModel(withoutExplain(workers as unknown as PlanDocument));
  const flows = flowsOf(model, texts);
  expect(flows.map((flow) => flow.name)).toEqual(["stations", "tracks", "plays", "credits", "Aggregate", "Top 8"]);
  expect(flows.find((flow) => flow.name === "plays")).toMatchObject({ workers: 8, steps: ["scan", "filter", "join tracks", "join stations", "build hash table"] });
  for (const flow of flows) expect(flow.end).toBeGreaterThanOrEqual(flow.begin);
});

test("an axis has round numbers", () => {
  expect(ticks(21.5, 8)).toEqual([0, 5, 10, 15, 20]);
  expect(ticks(0, 8)).toEqual([0]);
});

test("the stages stand in the lines of the query", () => {
  const lines = documents.main.query.split("\n").length;
  const items = syntaxTree(documents.main, texts);
  const logical = logicalPlan(documents.main, texts);
  const { chips, arrows } = physicalPlan(documents.main, texts);
  for (const { row } of [...items, ...logical, ...chips]) expect(row).toBeLessThan(lines);
  expect(new Set(chips.map((chip) => chip.row)).size).toBe(chips.length);
  expect(arrows.length).toBeGreaterThan(0);
});

const rule = (name: RuleName) => {
  const found = documents.main.decisions.rules.find((one) => one.name === name);
  if (!found) throw new Error(name);
  return found;
};

test("a rule is shown before and after", () => {
  const view = ruleView(rule("move-conditions"), texts);
  expect(view.headline).toBe("Lines 11, 12 and 13 move into the scans");
  expect(view.arrows).toHaveLength(3);
  const ids = new Set([...view.before.map((chip) => `before-${chip.id}`), ...view.after.map((chip) => `after-${chip.id}`)]);
  for (const arrow of view.arrows) expect(ids.has(arrow.from) && ids.has(arrow.to)).toBe(true);
});

test("every rule has a sentence in both languages", () => {
  for (const one of documents.main.decisions.rules) {
    for (const language of [texts, turkish]) expect(summaryOf(one, documents.main, language), one.name).not.toMatch(/^$|\{/);
  }
});
