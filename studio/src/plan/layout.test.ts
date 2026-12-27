import { expect, test } from "vitest";
import { documents } from "../testing/fake-engine.ts";
import { isSimple, joinsOf, layoutLanes, layoutPair, layoutRoomy, measurePair, type Box, type Layout, type Level } from "./layout.ts";
import { createModel, type Model } from "./model.ts";

const main = createModel(documents.main);
const large = createModel(documents.large);
const forced = createModel(documents.forced);
const nothing = new Set<number>();

const cross = (a: Box, b: Box) =>
  a.x < b.x + b.width - 1 && b.x < a.x + a.width - 1 && a.y < b.y + b.height - 1 && b.y < a.y + a.height - 1;

function check(layout: Layout, boxes: "bars" | "all"): void {
  const all = layout.shapes.flatMap(({ bar, label }) => (boxes === "all" && label.width > 8 ? [bar, label] : [bar]));
  for (const box of all) {
    expect(box.x).toBeGreaterThanOrEqual(-1);
    expect(box.y).toBeGreaterThanOrEqual(-1);
    expect(box.x + box.width).toBeLessThanOrEqual(layout.width + 1);
    expect(box.y + box.height).toBeLessThanOrEqual(layout.height + 1);
  }
  all.forEach((box, index) => {
    for (const other of all.slice(index + 1)) expect(cross(box, other), JSON.stringify([box, other])).toBe(false);
  });
}

test.each([
  [996, 780],
  [820, 780],
  [996, 560],
])("a plan with few steps has all of them side by side at %i × %i", (width, height) => {
  expect(isSimple(main)).toBe(true);
  const layout = layoutRoomy(main, { width, height, clear: 0 });
  expect(layout.shapes).toHaveLength(main.blocks.length);
  check(layout, "bars");
});

test("the height of a step is its time, and the width of an edge its rows", () => {
  const { shapes, edges } = layoutRoomy(main, { width: 996, height: 780, clear: 0 });
  const slowest = shapes.find((shape) => shape.block === main.slowest);
  expect(Math.max(...shapes.map((shape) => shape.bar.height))).toBe(slowest?.bar.height);
  expect(edges).toHaveLength(main.blocks.length - 1);
});

test.each<Level>([0, 1, 2])("a large plan has no steps on top of each other at level %i", (level) => {
  expect(isSimple(large)).toBe(false);
  const layout = layoutLanes(large, { level, width: 996, height: 738, folded: nothing });
  expect(layout.shapes.length).toBeGreaterThan(30);
  expect(layout.heads).toHaveLength(5);
  check(layout, "all");
});

test("a folded part is one block", () => {
  const open = layoutLanes(large, { level: 0, width: 996, height: 738, folded: nothing });
  const folded = new Set(open.heads.map((head) => head.block.id));
  const closed = layoutLanes(large, { level: 0, width: 996, height: 738, folded });
  expect(closed.shapes.length).toBeLessThan(open.shapes.length / 3);
  expect(closed.heads.every((head) => head.folded)).toBe(true);
  check(closed, "all");
});

test("a plan fits the width of a small screen", () => {
  const { width } = layoutLanes(main, { level: 2, width: 390, height: 520, folded: nothing, narrow: true, margin: 0 });
  expect(width).toBeLessThanOrEqual(390);
});

test("two plans next to each other have the same scale", () => {
  const measures = measurePair([main, forced], 620);
  const heights = (model: Model) => layoutPair(model, measures, 620).shapes.filter((shape) => shape.form === "bar").map((shape) => shape.bar.height);
  expect(heights(main)).toHaveLength(joinsOf(main).length);
  expect(Math.max(...heights(main))).toBeGreaterThan(Math.max(...heights(forced)));
  check(layoutPair(main, measures, 620), "all");
  expect(layoutPair(main, measures, 620, 320).width).toBe(320);
});
