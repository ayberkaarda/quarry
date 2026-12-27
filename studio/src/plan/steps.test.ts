import { expect, test } from "vitest";
import { createTexts } from "../i18n/index.ts";
import { documents, notRun, stepDocuments } from "../testing/fake-engine.ts";
import { layoutLanes, layoutPair, layoutRoomy, measurePair, type Layout } from "./layout.ts";
import { createModel, inputsOf, joinParts, offBy, originOf, spineOf, type Block, type Model } from "./model.ts";
import { groupOf, renameTables, tableNames } from "./names.ts";
import { physicalPlan, ruleView } from "./stages.ts";
import type { PlanDocument } from "./types.ts";
import { explain, spoken, subtitle, title, verdict } from "./words.ts";

const kinds = Object.entries(stepDocuments) as [keyof typeof stepDocuments, PlanDocument][];
const everything: [string, PlanDocument][] = [...kinds, ...Object.entries(documents)];
const texts = createTexts("en");
const modelOf = (name: keyof typeof stepDocuments) => createModel(stepDocuments[name]);
const find = (model: Model, name: string): Block => {
  const block = model.blocks.find((one) => title(one, texts) === name);
  if (!block) throw new Error(`there is no ${name}`);
  return block;
};

test("the plans have every kind of join and of step", () => {
  const operations = new Set(kinds.flatMap(([, plan]) => plan.steps.map((step) => step.operation)));
  for (const kind of ["inner", "left", "full", "semi", "anti", "single", "mark", "cross"]) expect(operations).toContain(`${kind} join`);
  for (const kind of ["scan", "filter", "aggregate", "distinct", "sort", "limit", "union all", "one row"]) expect(operations).toContain(kind);
  const endings = new Set(kinds.flatMap(([, plan]) => plan.steps.map((step) => step.actual?.ending)));
  expect([...endings].sort()).toEqual(["complete", "not run", "stopped"]);
});

// The files are read by people: each sentence in them is true for the plan above it.
test.each(["en", "tr"] as const)("what is said about each step, in %s", async (language) => {
  const spokenTexts = createTexts(language);
  const describe = (plan: PlanDocument) =>
    createModel(plan).blocks.map((block) => {
      const { came, expected } = block;
      return `  ${title(block, spokenTexts)} | ${expected} -> ${came ?? "?"} | ${verdict(block, spokenTexts)}\n    ${subtitle(block, spokenTexts)}\n    ${explain(block, spokenTexts)}`;
    });
  const parts = kinds.map(([name, plan]) => [`# ${name}`, plan.query, "after the run", ...describe(plan), "before it", ...describe(notRun(plan))].join("\n"));
  await expect(`${parts.join("\n\n")}\n`).toMatchFileSnapshot(`../testing/documents/steps.${language}.txt`);
});

test("numbers of rows in a sentence are numbers of the plan", () => {
  for (const [name, plan] of everything) {
    const model = createModel(plan);
    for (const block of model.blocks) {
      const near = [block, ...inputsOf(block)];
      const known = new Set(
        near.flatMap(({ expected, came, tableRows, limit, core }) => [expected, came, tableRows, limit?.rows, limit?.offset, core.limit?.rows]),
      );
      if (block.left && block.right) known.add((block.left.came ?? 0) * (block.right.came ?? 0));
      const file = block.core.actual?.file;
      if (file) known.add(file.groupsSkipped).add(file.groupsSkipped + file.groupsRead);
      if (block.kind === "union") known.add(block.sides.length);
      // For each row of the input that is drawn below.
      if (block.kind === "join" && block.spine) {
        const shares = [
          block.expected / Math.max(1, block.spine.expected),
          (block.came ?? 0) / Math.max(1, block.spine.came ?? 0),
        ];
        for (const share of shares) known.add(Number(share < 1 ? share.toPrecision(3) : share.toFixed(2)));
      }
      const sentence = explain(block, texts).replaceAll(/“[^”]*”|[\d,.]+%/g, "");
      const written = [...sentence.matchAll(/(?<!\w)\d[\d,]*(?:\.\d+)?/g)].map(([number]) => Number(number.replaceAll(",", "")));
      for (const number of written) expect(known.has(number), `${name}: ${sentence}`).toBe(true);
    }
  }
});

test("a join is named after the side that its rows look for partners in", () => {
  const tableOn = (name: keyof typeof stepDocuments, side: "left" | "right") => {
    const join = modelOf(name).blocks.find((block) => block.kind === "join");
    return join?.[side]?.tables.join();
  };
  expect([tableOn("anti join", "left"), tableOn("anti join", "right")]).toEqual(["tracks", "plays"]);
  expect(find(modelOf("anti join"), "Anti join plays").core.operation).toBe("anti join");
  expect(find(modelOf("right join"), "Left join plays").left?.tables).toEqual(["stations"]);
  for (const [, plan] of everything) {
    for (const block of createModel(plan).blocks) {
      if (block.kind !== "join") continue;
      const [left, right] = plan.steps.filter((step) => step.parent === block.core.id);
      expect([block.left?.id, block.right?.id]).toEqual([left?.id, right?.id]);
    }
  }
});

test("the parts of a join are its keys, its other conditions, and whether it is an IN", () => {
  const partsOf = (name: keyof typeof stepDocuments) => {
    const join = modelOf(name).blocks.find((block) => block.kind === "join");
    return join && joinParts(join);
  };
  expect(partsOf("full join")).toEqual({ key: "track_id", condition: "instrument = 'flute'", isIn: false });
  expect(partsOf("anti join, NOT IN")).toEqual({ key: "track_id", condition: "", isIn: true });
  expect(partsOf("inner join, conditions")).toEqual({ key: "", condition: "station_id < b.station_id", isIn: false });
  expect(partsOf("cross join")).toEqual({ key: "", condition: "", isIn: false });
});

test("a step that a limit has ended is not judged, and it says how it ended", () => {
  let stopped = 0;
  for (const [, plan] of everything) {
    for (const block of createModel(plan).blocks) {
      const ending = block.steps.find((step) => step.operation !== "project")?.actual?.ending;
      expect(block.ending).toBe(ending);
      if (ending === "complete") {
        expect(verdict(block, texts)).not.toMatch(/not run|stopped/);
        continue;
      }
      stopped += 1;
      expect(block.mark).toBe("fine");
      expect(verdict(block, texts)).toBe(ending === "stopped" ? "stopped early" : "not run");
    }
  }
  expect(stopped).toBeGreaterThan(8);
  // The large input is the one that looks for partners, and not the one with the most steps.
  const large = modelOf("limit, large side");
  expect(find(large, "Scan plays").ending).toBe("stopped");
  expect(find(large, "Join credits").ending).toBe("complete");
});

test("rows that an OFFSET leaves out were read, and a scan is not blamed for them", () => {
  const behind = modelOf("offset, behind the end");
  const scan = find(behind, "Scan stations");
  expect([scan.expected, scan.came, scan.mark, verdict(scan, texts)]).toEqual([40, 40, "fine", "as expected"]);
  expect(explain(scan, texts)).toMatch(/^All 40 rows are read/);
  const skip = find(behind, "Skip 100");
  expect([skip.came, skip.read, skip.empty, skip.mark]).toEqual([0, 40, null, "fine"]);
  expect(explain(skip, texts)).toBe("The first 100 rows are left out.");
  expect(find(modelOf("offset"), "Scan stations").came).toBe(40);
});

test("a scan that was at its end before the limit had enough is not told to have stopped", () => {
  expect(find(modelOf("limit, all rows"), "Scan stations").ending).toBe("complete");
  const parts = modelOf("limit, one part whole");
  expect([find(parts, "Scan stations").ending, find(parts, "Scan stations").came]).toEqual(["complete", 40]);
  expect(find(parts, "Scan tracks").ending).toBe("stopped");
});

test("an error begins where the estimate is off by a factor of two", () => {
  for (const [name, plan] of everything) {
    for (const block of createModel(plan).blocks) {
      if (block.ending !== "complete") continue;
      const [came, expected] = [Math.max(1, block.came ?? 0), Math.max(1, block.expected)];
      const wrong = Math.max(came / expected, expected / came) >= 2;
      expect(block.mark !== "fine", `${name}: ${title(block, texts)}`).toBe(wrong);
      if (block.mark === "inherited") expect(originOf(block)).not.toBe(block);
    }
  }
  const scan = documents.main.steps.find((step) => step.text.startsWith("scan credits"));
  if (!scan) throw new Error("there is no such scan");
  const markWith = (rows: number) => {
    const steps = documents.main.steps.map((step) =>
      step === scan && step.actual ? { ...step, estimate: { ...step.estimate, rows: 100 }, actual: { ...step.actual, rows } } : step,
    );
    return createModel({ ...documents.main, steps }).byStep.get(scan.id)?.mark;
  };
  expect([markWith(199), markWith(200), markWith(51), markWith(50)]).toEqual(["fine", "own", "fine", "own"]);
});

test("a mark says in which direction the estimate was wrong", () => {
  for (const [, plan] of everything) {
    for (const block of createModel(plan).blocks) {
      if (block.mark !== "own") continue;
      const more = (block.came ?? 0) > block.expected;
      expect(verdict(block, texts)).toBe(`${texts.factor(offBy(block))} too ${more ? "few" : "many"} expected`);
      expect(verdict(block, texts, "short")).toBe(`${texts.factor(offBy(block))} too ${more ? "few" : "many"}`);
    }
  }
});

test("without rows from an input there was nothing to do, and that is no mistake of the step", () => {
  const model = modelOf("no rows");
  const join = find(model, "Join credits");
  expect(join.mark).toBe("inherited");
  expect(title(originOf(join), texts)).toBe("Scan credits");
  expect(explain(join, texts)).toBe("No rows came from “Scan credits”, so there was nothing to do here.");
});

test("what is spoken has the numbers of the step", () => {
  const join = find(modelOf("full join"), "Full join credits");
  expect(spoken(join, texts).replace(/, [\d.<]+\u00a0ms/, "")).toBe(
    "Full join credits, 32,120 rows expected, 149,184 rows came, 4.6× too few expected",
  );
});

test("the width of each edge is its rows, and its core the rows that were expected", () => {
  const nothing = new Set<number>();
  for (const [name, plan] of everything) {
    const model = createModel(plan);
    const layouts: Layout[] = [
      layoutRoomy(model, { width: 996, height: 780, clear: 0 }),
      layoutLanes(model, { level: 1, width: 996, height: 738, folded: nothing }),
      layoutPair(model, measurePair([model], 620), 620),
    ];
    for (const { edges } of layouts) {
      const [widest] = [...edges].sort((a, b) => b.width - a.width);
      if (!widest?.block.came) continue;
      const scale = widest.width / widest.block.came;
      for (const { block, width, expected } of edges) {
        expect(width, name).toBeCloseTo((block.came ?? 0) * scale, 6);
        expect(expected, name).toBeCloseTo(block.expected * scale, 6);
      }
    }
  }
});

test("a plan that fits the screen has no name below its end", () => {
  for (const [name, plan] of Object.entries({ main: documents.main, ...stepDocuments })) {
    // These have lanes, or more joins than there is room for.
    if (plan.steps.some((step) => step.operation === "union all") || name === "too many orders") continue;
    for (const one of [plan, notRun(plan)]) {
      const { height } = layoutRoomy(createModel(one), { width: 996, height: 780, clear: 464 });
      expect(height, name).toBe(780);
    }
  }
});

test("the height of each step is its time", () => {
  const model = createModel(documents.main);
  const { shapes } = layoutRoomy(model, { width: 996, height: 780, clear: 0 });
  const scale = Math.max(...shapes.map(({ bar }) => bar.height)) / (model.slowest?.milliseconds ?? 0);
  for (const { block, bar } of shapes) expect(bar.height).toBeCloseTo(Math.max(3, block.milliseconds * scale), 6);
});

test("the physical plan has the order in which the steps run", () => {
  const orderOf = (plan: PlanDocument) =>
    [...physicalPlan(plan, texts).chips].sort((a, b) => (a.order ?? 0) - (b.order ?? 0)).map((chip) => chip.text);
  expect(orderOf(stepDocuments["inner join, conditions"])).toEqual(["Scan stations", "Scan stations", "Join", "Hash aggregate"]);
  expect(orderOf(stepDocuments["left join"])).toEqual(["Scan plays", "Scan tracks", "Hash join", "Hash aggregate"]);
  expect(orderOf(stepDocuments.union)).toEqual(["Scan stations", "Scan tracks", "Union"]);
  // Each step runs after all of its inputs, and the right input of a join is in the hash table before the left one begins.
  for (const [, plan] of everything) {
    const { chips, model } = physicalPlan(plan, texts);
    const orders = new Map(chips.map((chip) => [chip.id, chip.order ?? 0]));
    const place = (block: Block) => orders.get(`b${block.id}`) ?? 0;
    for (const block of model.blocks) {
      for (const input of inputsOf(block)) if (block.kind !== "row") expect(place(input)).toBeLessThan(place(block));
      if (block.left && block.right) expect(place(block.right)).toBeLessThan(Math.min(...spineOf(block.left).map(place)));
    }
  }
});

test("the rule for the order of the joins shows which one runs first", () => {
  const rule = documents.main.decisions.rules.find((one) => one.name === "join-order");
  if (!rule) throw new Error("there is no such rule");
  const { before, after } = ruleView(rule, documents.main, texts);
  const joins = (chips: typeof before) => chips.filter((chip) => chip.id.startsWith("join")).map(({ row, text }) => [row + 1, text]);
  expect({ before: joins(before), after: joins(after) }).toMatchInlineSnapshot(`
    {
      "after": [
        [
          8,
          "Join, runs 3rd",
        ],
        [
          10,
          "Join, runs 2nd",
        ],
        [
          6,
          "Join, runs 1st",
        ],
      ],
      "before": [
        [
          10,
          "Join, runs 3rd",
        ],
        [
          8,
          "Join, runs 2nd",
        ],
        [
          6,
          "Join, runs 1st",
        ],
      ],
    }
  `);
});

test("of two joins below a third one, the right one runs first", () => {
  const rule = documents.forced.decisions.rules.find((one) => one.name === "join-order");
  const lines = rule?.after ?? [];
  // The forced order is ((p s) (k t)).
  const [root, ...inner] = lines.filter((line) => line.operation === "inner join");
  expect(inner.map((line) => line.depth)).toEqual([(root?.depth ?? 0) + 1, (root?.depth ?? 0) + 1]);
  if (!rule) throw new Error("there is no such rule");
  const { after } = ruleView(rule, documents.forced, texts);
  const textOf = (line: (typeof lines)[number] | undefined) =>
    after.find((chip) => chip.id === `join${line?.places[0]?.begin ?? ""}`)?.text;
  expect([root, ...inner].map(textOf)).toEqual(["Join, runs 3rd", "Join, runs 2nd", "Join, runs 1st"]);
});

test("the sentence about uneven keys has the share of the table and the share that the join gave", () => {
  const model = createModel(documents.main);
  const join = find(model, "Join tracks");
  const [side] = join.sides;
  const { percent, count } = texts;
  if (!side) throw new Error("the join has no other side");
  expect(explain(join, texts)).toBe(
    `The optimiser assumed that every track_id is equally frequent. The ${count(side.came ?? 0)} matching rows of tracks are ` +
      `${percent((side.came ?? 0) / 30_000)} of the table, but the join gave ` +
      `${percent((join.came ?? 0) / (join.spine?.came ?? 1))} as many rows as came from below.`,
  );
});

test("a name in an order is the table of its own group of joins", () => {
  const plan = stepDocuments["same names"];
  const orders = plan.decisions.joins.map((joins) => renameTables(joins.orders.at(-1)?.order ?? "", tableNames(joins)));
  expect(orders).toEqual(["plays ⋈ credits", "((plays ⋈ tracks) ⋈ stations) ⟕ a+b"]);
  const [inner, outer] = plan.decisions.joins;
  expect(groupOf(plan, outer?.orders[0]?.order ?? "")).toBe(outer);
  expect(groupOf(plan, "(x y)")).toBeNull();
  const relations = inner?.relations.map((one) => ({ ...one, table: "plays" })) ?? [];
  expect(inner && [...tableNames({ ...inner, relations })]).toEqual([]);
});
