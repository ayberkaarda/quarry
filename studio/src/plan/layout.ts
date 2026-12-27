import { below, inputsOf, size, spineOf, type Block, type Model } from "./model.ts";

/** Where everything of a plan is drawn, in pixels. Height is time, width is rows. */
export interface Layout {
  width: number;
  height: number;
  shapes: Shape[];
  edges: Edge[];
  /** Parts that can be folded. */
  heads: Head[];
}

export interface Box {
  x: number;
  y: number;
  width: number;
  height: number;
}

export interface Shape {
  block: Block;
  /** A step below the last one, an input at the side, a line over all parts, or a whole part in one block. */
  form: "bar" | "stub" | "rail" | "post";
  bar: Box;
  label: Box & { side: "left" | "right" };
}

export interface Edge {
  /** The block that gives the rows. */
  block: Block;
  /** The middle of the edge, as the path of an SVG. */
  path: string;
  /** The rows that came, and the ones that were expected. */
  width: number;
  expected: number;
  /** Where the number can stand. */
  middle: { x: number; y: number };
  /** Two lines for an estimate that is wider than the edge. */
  outline: [string, string] | null;
}

export interface Head {
  block: Block;
  x: number;
  y: number;
  folded: boolean;
}

/** Below this width an edge is dashed, because nobody could see it. */
export const thinBelow = 2;
/** The least height of a step. */
const thinStep = 3;
/** Steps that have not run have no time to show. */
const waitingStep = 14;

const straight = (x: number, from: number, to: number) => `M${round(x)} ${round(from)}V${round(to)}`;
const round = (value: number) => Math.round(value * 10) / 10;
const clamp = (value: number, least: number, most: number) => Math.min(most, Math.max(least, value));

interface Measures {
  /** Pixels for one millisecond and for one row. */
  time: number;
  rows: number;
  ran: boolean;
}

function heightOf(block: Block, { time, ran }: Measures): number {
  return ran ? Math.max(thinStep, block.milliseconds * time) : waitingStep;
}

function edge(block: Block, path: string, measures: Measures, middle: Edge["middle"], x?: number): Edge {
  const width = (block.came ?? 0) * measures.rows;
  const expected = block.expected * measures.rows;
  // An outline only makes sense if it can be told from the edge itself.
  const wider = block.mark !== "fine" && block.ratio < 1 && expected >= width + 4 && x !== undefined;
  const line = (at: number) => path.replace(/^M[\d.-]+/, `M${round(at)}`);
  return {
    block,
    path,
    width,
    expected,
    middle,
    outline: wider ? [line(x - expected / 2), line(x + expected / 2)] : null,
  };
}

/** Whether a plan is one line of steps with single tables at its side. Then there is room for words. */
export function isSimple(model: Model): boolean {
  const chain = spineOf(model.root);
  return (
    chain.length <= 10 &&
    chain.every((block) => block.kind !== "union" && block.sides.every((side) => size(side) === 1)) &&
    chain.filter((block) => block.sides.length > 0).length <= 6
  );
}

// ---- One line of steps

export interface RoomyOptions {
  width: number;
  height: number;
  /** Nothing may be on the right above this line, because the headline is there. */
  clear: number;
}

/** The steps from top to bottom in the middle, their names on the left and the other tables on the right. */
export function layoutRoomy(model: Model, { width, height, clear }: RoomyOptions): Layout {
  const scale = clamp(width / 996, 0.8, 1);
  const chain = spineOf(model.root);
  const bar = { x: 270 * scale, width: 180 * scale };
  const top = clear > 0 ? 92 : 40;
  // The name of the last step is higher than a thin step. Without times the inputs at the side end a little below it.
  const room = height - top - (model.ran ? 42 : 48);
  const measures = measure(model, {
    ran: model.ran,
    room: room * 0.27,
    chain: chain.reduce((all, block) => all + block.milliseconds, 0),
    slowest: [64, Math.min(150, room * 0.24)],
    edge: 120 * scale,
  });

  const heights = chain.map((block) => heightOf(block, measures));
  const taken = heights.reduce((all, value) => all + value, 0);
  const even = (room - taken) / Math.max(1, chain.length - 1);
  const shapes: Shape[] = [];
  const edges: Edge[] = [];
  let y = top;
  let sideFrom = clear;
  const layoutEnd = height - 12;
  chain.forEach((block, index) => {
    const own = heights[index] ?? thinStep;
    const next = heights[index + 1] ?? 0;
    // Two names never touch each other.
    const gap = Math.max(even, 64 - (own + next) / 2, 30);
    shapes.push({
      block,
      form: "bar",
      bar: { x: bar.x, y, width: bar.width, height: own },
      label: { x: 24 * scale, y: y + own / 2 - 29, width: bar.x - 34 * scale, height: 58, side: "left" },
    });
    const end = y + own;
    for (const side of block.sides) {
      const height = heightOf(side, measures);
      // Nearer to its step if its name would be below the end of the screen.
      const last = layoutEnd - Math.max(height, height / 2 + 29);
      const from = Math.max(Math.min(end + clamp(gap, 60, 110) * 1.15, Math.max(end + 40, last)), sideFrom);
      sideFrom = from + Math.max(height, 3) + 65;
      const stub = { x: 560 * scale, y: from, width: 60 * scale, height };
      const labelX = stub.x + stub.width + 12;
      shapes.push({
        block: side,
        form: "stub",
        bar: stub,
        label: { x: labelX, y: from + height / 2 - 29, width: width - labelX - 24, height: 58, side: "right" },
      });
      const thick = Math.max(2, (side.came ?? 0) * measures.rows);
      const start = stub.x + stub.width / 2;
      const into = bar.x + bar.width - Math.max(20, 14 + thick / 2);
      const drop = from - end;
      const path = `M${round(start)} ${round(from)}C${round(start)} ${round(end + drop * 0.42)} ${round(into)} ${round(end + drop * 0.62)} ${round(into)} ${round(end)}`;
      edges.push(edge(side, path, measures, { x: start, y: from - 20 }));
    }
    const input = chain[index + 1];
    if (input) {
      const thick = (input.came ?? 0) * measures.rows;
      const x = Math.min(bar.x + 80 * scale, bar.x + 126 * scale - thick / 2);
      edges.push(edge(input, straight(x, end, end + gap), measures, { x, y: end + gap / 2 }, x));
    }
    y = end + gap;
  });
  const lowest = Math.max(...shapes.map(({ bar, label }) => Math.max(bar.y + bar.height, label.y + label.height)));
  return { width, height: Math.max(height, lowest + 12), shapes, edges, heads: [] };
}

interface Room {
  ran: boolean;
  /** The pixels for the time of the longest chain. */
  room: number;
  chain: number;
  /** The least and the most pixels for the slowest step. */
  slowest: [number, number];
  /** The width of the edge with the most rows. */
  edge: number;
}

function measure(model: Model, { ran, room, chain, slowest, edge }: Room): Measures {
  const most = model.slowest?.milliseconds ?? 1;
  const time = clamp(chain > 0 ? room / chain : 0, slowest[0] / most, slowest[1] / most);
  return { time, rows: edge / model.mostRows, ran };
}

// ---- Many steps

export type Level = 0 | 1 | 2;

interface Lane {
  /** From the beginning of one lane to the next one. */
  width: number;
  bar: number;
  /** Room for the inputs at the side. */
  left: number;
  edge: number;
  label: number;
  gap: number;
}

/** What is written next to a step decides how much room it needs. */
export const lanes: Record<Level, Lane> = {
  0: { width: 188, bar: 78, left: 22, edge: 72, label: 34, gap: 14 },
  1: { width: 322, bar: 92, left: 78, edge: 84, label: 36, gap: 22 },
  2: { width: 432, bar: 120, left: 112, edge: 108, label: 54, gap: 26 },
};

export interface LanesOptions {
  level: Level;
  width: number;
  height: number;
  /** Parts that are one block, by the number of the block. */
  folded: ReadonlySet<number>;
  /** One lane that is as wide as a small screen. */
  narrow?: boolean;
  /** Room at the left and the right. */
  margin?: number;
}

const headHeight = 36;
const foldedLane = 104;

/** A side that is short enough for a mark next to the step. */
const isStub = (side: Block) => size(side) === 1 || (size(side) === 2 && side.kind !== "join" && side.kind !== "union");

export function layoutLanes(model: Model, options: LanesOptions): Layout {
  const { level, height, folded, narrow = false, margin = 20 } = options;
  const lane: Lane = narrow
    ? { ...lanes[2], width: options.width, left: 84, bar: clamp(options.width * 0.26, 88, 160), edge: 84 }
    : lanes[level];
  const longest = (block: Block): number =>
    block.milliseconds + Math.max(0, ...inputsOf(block).map((input) => longest(input)));
  const measures = measure(model, {
    ran: model.ran,
    room: height * 0.42 * (1 + level * 0.12),
    chain: longest(model.root),
    slowest: [48, 140 + level * 14],
    edge: lane.edge,
  });
  const shapes: Shape[] = [];
  const edges: Edge[] = [];
  const heads: Head[] = [];

  const sidesOf = (block: Block) => (block.kind === "union" ? [] : block.sides.filter((side) => !isStub(side)));
  const isFolded = (block: Block) => folded.has(block.id);

  /** The least height of the gap below a block. */
  function gapBelow(block: Block, next: Block): number {
    const own = heightOf(block, measures);
    const other = heightOf(next, measures);
    // The name of a union stands above its line.
    const names = next.kind === "union" ? lane.label / 2 - own / 2 + 26 : lane.label + 6 - (own + other) / 2;
    return Math.max(lane.gap, names, sidesOf(block).length > 0 ? lane.label / 2 - own / 2 + 30 : 0);
  }

  function widthOf(block: Block): number {
    if (isFolded(block)) return foldedLane;
    const chain = spineOf(block);
    const parts = chain.at(-1)?.kind === "union" ? (chain.at(-1)?.sides ?? []) : [];
    const own = Math.max(
      lane.width,
      parts.reduce((all, part) => all + widthOf(part), 0),
    );
    return chain.flatMap(sidesOf).reduce((all, side) => all + widthOf(side), own);
  }

  /** The least height from the top of a block to the end of its last input. */
  function leastHeight(block: Block): number {
    const chain = spineOf(block);
    let total = 0;
    chain.forEach((part, index) => {
      total += part.kind === "union" ? 4 : heightOf(part, measures);
      const next = chain[index + 1];
      if (next) total += gapBelow(part, next);
      if (part.kind === "union") total += 86 + Math.max(...part.sides.map((side) => leastPart(side)));
    });
    return total;
  }
  const leastPart = (block: Block) => (isFolded(block) ? 60 : leastHeight(block));

  /** Draws one part with its head. `from` is where its first edge begins. */
  function placePart(block: Block, x: number, y: number, bottom: number): void {
    heads.push({ block, x, y, folded: isFolded(block) });
    const from = y + headHeight + 6;
    if (isFolded(block)) {
      const all = below(block).reduce((sum, part) => sum + part.milliseconds, 0);
      const high = model.ran ? clamp(all * measures.time, 64, bottom - from - 40) : 64;
      const bar = { x: x + 8, y: bottom - high, width: 72, height: high };
      shapes.push({
        block,
        form: "post",
        bar,
        label: { x: x + 4, y: bar.y - 26, width: 96, height: 20, side: "right" },
      });
      edges.push(edge(block, straight(x + 44, from, bar.y - 30), measures, { x: x + 44, y: from }));
      return;
    }
    const middle = x + lane.left + lane.bar / 2;
    edges.push(edge(block, straight(middle, from, from + 36), measures, { x: middle, y: from + 18 }, middle));
    placeChain(block, x, from + 36, bottom);
  }

  function placeChain(first: Block, x: number, top: number, bottom: number): void {
    const chain = spineOf(first);
    const least = leastHeight(first);
    const last = chain.at(-1);
    const free = last?.kind === "union" ? 0 : (bottom - top - least) / Math.max(1, chain.length - 1);
    const stretch = clamp(free, 0, 70);
    const barX = x + lane.left;
    const middle = barX + lane.bar / 2;
    let y = top;
    // Inputs with steps of their own stand to the right of everything that is further down.
    const later: { block: Block; side: Block; y: number }[] = [];
    chain.forEach((block, index) => {
      if (block.kind === "union") {
        const wide = Math.max(
          lane.width - 8,
          block.sides.reduce((all, part) => all + widthOf(part), 0) - 12,
        );
        shapes.push({
          block,
          form: "rail",
          bar: { x, y, width: wide, height: 4 },
          label: { x: barX + lane.bar + 8, y: y - 24, width: lane.width, height: 20, side: "right" },
        });
        let at = x;
        for (const part of block.sides) {
          placePart(part, at, y + 14, bottom);
          at += widthOf(part);
        }
        return;
      }
      const high = heightOf(block, measures);
      const center = y + high / 2;
      shapes.push({
        block,
        form: "bar",
        bar: { x: barX, y, width: lane.bar, height: high },
        label: {
          x: barX + lane.bar + 8,
          y: center - lane.label / 2,
          // The names of the inputs of the next lane begin where this one ends.
          width: lane.width - lane.left - lane.bar - (level === 0 ? 6 : 14),
          height: lane.label,
          side: "right",
        },
      });
      for (const side of block.sides) {
        if (!isStub(side)) {
          later.push({ block, side, y: Math.max(y + high + 10, center + lane.label / 2 + 6) });
          continue;
        }
        const tick = level === 0 && !narrow ? 8 : lane.left - 26;
        const at = { x: x + tick, y: center - 10, width: 4, height: 20 };
        shapes.push({
          block: side,
          form: "stub",
          bar: at,
          label: { x: x - 4, y: center - 18, width: Math.max(0, tick - 4), height: 36, side: "left" },
        });
        const path = `M${round(at.x + 4)} ${round(center)}H${round(barX)}`;
        edges.push(edge(side, path, measures, { x: at.x, y: center }));
      }
      const next = chain[index + 1];
      if (!next) return;
      const gap = gapBelow(block, next) + stretch;
      edges.push(
        edge(next, straight(middle, y + high, y + high + gap), measures, { x: middle, y: y + high + gap / 2 }, middle),
      );
      y += high + gap;
    });
    const parts = last?.kind === "union" ? last.sides : [];
    let right =
      x +
      Math.max(
        lane.width,
        parts.reduce((all, part) => all + widthOf(part), 0),
      );
    for (const { block, side, y: at } of later.reverse()) {
      const start = barX + lane.bar - 6;
      const end = right + (isFolded(side) ? 44 : lane.left + lane.bar / 2);
      const from = shapes.find((shape) => shape.block === block)?.bar;
      const path = `M${round(start)} ${round((from?.y ?? 0) + (from?.height ?? 0))}V${round(at)}H${round(end)}V${round(at + 12)}`;
      edges.push(edge(side, path, measures, { x: end, y: at }));
      placePart(side, right, at + 12, bottom);
      right += widthOf(side);
    }
  }

  // The names of the first and of the last step need more room than the steps.
  const top = Math.max(22, lane.label / 2 + 4);
  const total = widthOf(model.root);
  const bottom = Math.max(height - top, top + leastHeight(model.root), top + tallest(model.root));
  /** The least height with all inputs that stand at the side. */
  function tallest(block: Block): number {
    if (isFolded(block)) return 100;
    let y = 0;
    let most = 0;
    const chain = spineOf(block);
    chain.forEach((part, index) => {
      const high = heightOf(part, measures);
      for (const side of sidesOf(part)) most = Math.max(most, y + high + lane.label + 100 + tallest(side));
      if (part.kind === "union") most = Math.max(most, ...part.sides.map((side) => y + 100 + tallest(side)));
      const next = chain[index + 1];
      y += high + (next ? gapBelow(part, next) : 0);
    });
    return Math.max(most, y);
  }
  placeChain(model.root, margin, top, bottom);
  return { width: total + 2 * margin, height: bottom + top, shapes, edges, heads };
}

// ---- Two plans next to each other

export interface PairMeasures {
  /** Pixels for a millisecond and for a row, the same ones in both plans. */
  time: number;
  rows: number;
}

/** The part of a plan in which the order of the joins matters. */
export function joinsOf(model: Model): Block[] {
  const chain = spineOf(model.root);
  const first = chain.findIndex((block) => block.kind === "join");
  return first < 0 ? chain : chain.slice(Math.max(0, first - 1));
}

export function measurePair(models: Model[], height: number): PairMeasures {
  const chains = models.map(joinsOf);
  const longest = Math.max(...chains.map((chain) => chain.reduce((all, block) => all + block.milliseconds, 0)), 0.001);
  const most = Math.max(...chains.flat().map((block) => block.milliseconds), 0.001);
  return {
    time: Math.min((height * 0.24) / longest, 90 / most),
    rows: 64 / Math.max(...models.map((model) => model.mostRows)),
  };
}

export function layoutPair(model: Model, { time, rows }: PairMeasures, height: number, wide = 424): Layout {
  const measures = { time, rows, ran: model.ran };
  const chain = joinsOf(model);
  const heights = chain.map((block) => heightOf(block, measures));
  const taken = heights.reduce((all, value) => all + value, 0);
  const gap = Math.max(52, (height - 32 - taken) / Math.max(1, chain.length - 1));
  const shapes: Shape[] = [];
  const edges: Edge[] = [];
  const [x, width, way] = [130, 120, 60].map((part) => Math.round(part * Math.min(1, wide / 424))) as [number, number, number];
  const middle = x + width / 2;
  let y = Math.max(12, 20 - (heights[0] ?? 0) / 2);
  chain.forEach((block, index) => {
    const own = heights[index] ?? thinStep;
    const center = y + own / 2;
    shapes.push({
      block,
      form: "bar",
      bar: { x, y, width, height: own },
      label: { x: 0, y: center - 18, width: x - 12, height: 36, side: "left" },
    });
    for (const side of block.sides) {
      shapes.push({
        block: side,
        form: "stub",
        bar: { x: x + width + way, y: center - 13, width: 4, height: 26 },
        label: { x: x + width + way + 12, y: center - 18, width: wide - x - width - way - 12, height: 36, side: "right" },
      });
      edges.push(edge(side, `M${x + width} ${round(center)}H${x + width + way}`, measures, { x: 0, y: center }));
    }
    const next = chain[index + 1];
    if (next) {
      const from = y + own;
      edges.push(edge(next, straight(middle, from, from + gap), measures, { x: middle, y: from + gap / 2 }, middle));
    }
    y += own + gap;
  });
  return { width: wide, height: y - gap + 12, shapes, edges, heads: [] };
}
