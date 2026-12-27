import type { Place, PlanDocument, Step } from "./types.ts";

/**
 * What the page draws. The engine has steps that do nearly nothing, such as passing columns on. They belong to
 * the block of the step below them, so that a reader sees one block for one idea. No number is lost by that.
 */
export type BlockKind = "scan" | "join" | "aggregate" | "distinct" | "sort" | "top" | "limit" | "filter" | "union" | "row";

/** Whether the estimate of a block was wrong, and whether that began in it or below it. */
export type Mark = "fine" | "own" | "inherited";

export interface Block {
  /** The number of its first step. */
  id: number;
  kind: BlockKind;
  /** All of its steps, the last one first. */
  steps: Step[];
  /** The step that gives it its kind. */
  core: Step;
  expected: number;
  /** Null if the query has not run. */
  came: number | null;
  /** Rows of all inputs, or what a scan has read. */
  read: number | null;
  milliseconds: number;
  expectedMilliseconds: number;
  /** came / expected, both at least 1. */
  ratio: number;
  mark: Mark;
  /** The input that is drawn below, from which most of the work comes. */
  spine: Block | null;
  /** The other inputs. */
  sides: Block[];
  parent: Block | null;
  /** The tables below it, in the order of the plan. */
  tables: string[];
  /** Only for a scan. */
  table: string | null;
  /** The rows of the table, only for a scan. */
  tableRows: number;
  /** Rows of a limit or a top. */
  most: number | null;
  /** A limit above it had enough before it was at its end. */
  stopped: boolean;
}

export interface Model {
  document: PlanDocument;
  root: Block;
  /** From the last step to the first one, inputs at the side before the spine. */
  blocks: Block[];
  byStep: Map<number, Block>;
  ran: boolean;
  /** What the shares are of. With several workers it is the time of all of them. */
  milliseconds: number;
  /** The block with the most time, if there is one. */
  slowest: Block | null;
  /** The most rows that go from one block to another. */
  mostRows: number;
}

/** From this factor on an estimate is called wrong. */
export const wrongFrom = 2;

const joins = new Set([
  "inner join",
  "left join",
  "full join",
  "semi join",
  "anti join",
  "single join",
  "mark join",
  "cross join",
]);

export const isJoin = (operation: string) => joins.has(operation);

/** The name of the table and the one that the query uses for it. */
export function readScan(text: string): { table: string; alias: string; columns: string[] } {
  const colon = text.indexOf(": ");
  const names = text.slice("scan ".length, colon < 0 ? undefined : colon);
  const as = names.lastIndexOf(" AS ");
  const table = as < 0 ? names : names.slice(0, as);
  return {
    table,
    alias: as < 0 ? table : names.slice(as + 4),
    columns: colon < 0 ? [] : text.slice(colon + 2).split(", "),
  };
}

const factor = (ratio: number) => Math.max(ratio, 1 / ratio);

/** How far the estimate is off, at least 1. */
export const offBy = (block: Block) => factor(block.ratio);

export function createModel(document: PlanDocument): Model {
  const { steps } = document;
  const inputs = new Map<number, Step[]>(steps.map((step) => [step.id, []]));
  for (const step of steps) if (step.parent !== null) inputs.get(step.parent)?.push(step);
  const inputsOf = (step: Step) => inputs.get(step.id) ?? [];

  /** The step below that is neither a project nor, if wanted, a filter, with all on the way. */
  function lookThrough(step: Step, filters: boolean): Step[] {
    const way = [step];
    for (let below = inputsOf(step)[0]; below; below = inputsOf(below)[0]) {
      way.push(below);
      if (below.operation !== "project" && !(filters && below.operation === "filter")) break;
    }
    return way;
  }

  function gather(first: Step): { chain: Step[]; kind: BlockKind } {
    const chain = first.operation === "project" ? lookThrough(first, false) : [first];
    const core = chain.at(-1) ?? first;
    const operation = core.operation;
    if (operation === "limit") {
      const way = lookThrough(core, false);
      const sort = way.at(-1);
      if (sort?.operation === "sort" && /, top \d+$/.test(sort.text))
        return { chain: [...chain, ...way.slice(1)], kind: "top" };
      return { chain, kind: "limit" };
    }
    if (operation === "filter") {
      const way = lookThrough(core, true);
      if (way.at(-1)?.operation === "scan") return { chain: [...chain, ...way.slice(1)], kind: "scan" };
      return { chain, kind: "filter" };
    }
    if (isJoin(operation)) return { chain, kind: "join" };
    if (operation === "union all") return { chain, kind: "union" };
    if (operation === "one row" || operation === "project") return { chain, kind: "row" };
    if (["scan", "aggregate", "distinct", "sort"].includes(operation)) return { chain, kind: operation as BlockKind };
    return { chain, kind: "filter" };
  }

  const byStep = new Map<number, Block>();
  const sum = (values: number[]) => values.reduce((all, value) => all + value, 0);

  function build(first: Step, parent: Block | null): Block {
    const { chain, kind } = gather(first);
    const core = chain.at(-1) ?? first;
    const scan = kind === "scan" ? readScan(core.text) : null;
    const limit = chain.find((step) => step.operation === "limit");
    const block: Block = {
      id: first.id,
      kind,
      steps: chain,
      core,
      expected: first.estimate.rows,
      came: first.actual?.rows ?? null,
      read: core.actual ? (kind === "scan" ? core.actual.rows : sum(core.actual.inputRows)) : null,
      milliseconds: sum(chain.map((step) => step.actual?.milliseconds ?? 0)),
      expectedMilliseconds: sum(chain.map((step) => step.estimate.milliseconds)),
      ratio: first.actual ? Math.max(first.actual.rows, 1) / Math.max(first.estimate.rows, 1) : 1,
      mark: "fine",
      spine: null,
      sides: [],
      parent,
      tables: scan ? [scan.table] : [],
      table: scan?.table ?? null,
      tableRows: scan ? core.estimate.rows : 0,
      most: limit ? Number(/limit (\d+)/.exec(limit.text)?.[1] ?? NaN) || null : null,
      stopped: false,
    };
    for (const step of chain) byStep.set(step.id, block);
    const below = inputsOf(core).map((step) => build(step, block));
    if (kind === "union") {
      block.sides = below;
    } else {
      // The input with the most steps goes on downwards, and of equal ones the one with the most rows.
      const weight = (input: Block) => [size(input), input.came ?? input.expected] as const;
      const [spine] = [...below].sort((a, b) => {
        const [one, other] = [weight(a), weight(b)];
        return other[0] - one[0] || other[1] - one[1];
      });
      block.spine = spine ?? null;
      block.sides = below.filter((input) => input !== spine);
    }
    if (!scan) block.tables = below.flatMap((input) => input.tables);
    if (document.measured) judge(block);
    return block;
  }

  const [first] = steps;
  if (!first) throw new Error("a plan has at least one step");
  const root = build(first, null);
  markStopped(root, false);

  const blocks: Block[] = [];
  const visit = (block: Block) => {
    blocks.push(block);
    for (const side of block.sides) visit(side);
    if (block.spine) visit(block.spine);
  };
  visit(root);

  const all = sum(blocks.map((block) => block.milliseconds));
  const slowest = blocks.reduce((most, block) => (block.milliseconds > most.milliseconds ? block : most), root);
  return {
    document,
    root,
    blocks,
    byStep,
    ran: document.measured !== null,
    milliseconds: Math.max(all, document.measured?.threads === 1 ? document.measured.milliseconds : 0),
    slowest: slowest.milliseconds > 0 ? slowest : null,
    mostRows: Math.max(1, ...blocks.slice(1).map((block) => block.came ?? block.expected)),
  };
}

export const inputsOf = (block: Block): Block[] => (block.spine ? [...block.sides, block.spine] : block.sides);

/** How many blocks there are from this one on. */
export function size(block: Block): number {
  return inputsOf(block).reduce((all, input) => all + size(input), 1);
}

/** The blocks from this one down to the last input. */
export function spineOf(block: Block): Block[] {
  const chain: Block[] = [];
  for (let next: Block | null = block; next; next = next.spine) chain.push(next);
  return chain;
}

/** All blocks from this one on. */
export function below(block: Block): Block[] {
  return [block, ...inputsOf(block).flatMap(below)];
}

/** An error that comes from an input is not a mistake of this block. */
function judge(block: Block): void {
  if (factor(block.ratio) < wrongFrom) return;
  const wrong = inputsOf(block).filter((input) => input.mark !== "fine");
  const together = wrong.reduce((all, input) => all * input.ratio, 1);
  const explained = [together, ...wrong.map((input) => input.ratio)].some(
    (ratio) => ratio !== 1 && factor(block.ratio / ratio) < wrongFrom,
  );
  block.mark = wrong.length > 0 && explained ? "inherited" : "own";
}

/** Steps below a LIMIT end early. That they gave fewer rows than there are is no wrong estimate. */
function markStopped(block: Block, stopped: boolean): void {
  if (stopped && block.ratio < 1) {
    block.stopped = true;
    block.mark = "fine";
  }
  const passes = block.kind === "limit" || (stopped && ["filter", "union", "join", "scan"].includes(block.kind));
  if (block.spine) markStopped(block.spine, passes);
  // The hash table of a join always takes all rows.
  for (const side of block.sides) markStopped(side, passes && block.kind === "union");
}

/** The block in which an error began that this one has inherited. */
export function originOf(block: Block): Block {
  if (block.mark !== "inherited") return block;
  const [next] = inputsOf(block)
    .filter((input) => input.mark !== "fine")
    .sort((a, b) => offBy(b) - offBy(a));
  return next ? originOf(next) : block;
}

/** The columns of a join, if both sides have the same name for them, or else the condition. */
export function joinKey(block: Block): string {
  const [, on = "", condition = ""] = /^[a-z]+ join(?: on (.*?))?(?: if (.*))?$/.exec(block.core.text) ?? [];
  const keys = on
    .split(" AND ")
    .map((key) => /^(?:[^ ]*\.)?([^ .]+) = (?:[^ ]*\.)?([^ .]+)$/.exec(key))
    .map((match) => (match && bare(match[1]) === bare(match[2]) ? bare(match[1]) : null));
  if (on && keys.every((key) => key !== null)) return keys.join(", ");
  return on || condition;
}

/** Without the number that tells equal names of columns apart. */
const bare = (name = "") => name.replace(/#\d+$/, "");

/** Parts of a text that are joined by AND outside of parentheses and quotes. */
export function conjuncts(text: string): string[] {
  const parts: string[] = [];
  let depth = 0;
  let quoted = false;
  let begin = 0;
  for (let index = 0; index < text.length; index += 1) {
    const sign = text[index];
    if (sign === "'") quoted = !quoted;
    else if (quoted) continue;
    else if (sign === "(") depth += 1;
    else if (sign === ")") depth -= 1;
    else if (depth === 0 && text.startsWith(" AND ", index) && !/ BETWEEN [^ ]+$/.test(text.slice(begin, index))) {
      parts.push(text.slice(begin, index));
      begin = index + 5;
      index += 4;
    }
  }
  parts.push(text.slice(begin));
  return parts.map((part) => {
    const whole = part.startsWith("(") && part.endsWith(")") && closes(part) === part.length - 1;
    return whole ? part.slice(1, -1) : part;
  });
}

/** Where the first parenthesis is closed. */
function closes(text: string): number {
  let depth = 0;
  let quoted = false;
  for (let index = 0; index < text.length; index += 1) {
    if (text[index] === "'") quoted = !quoted;
    else if (!quoted && text[index] === "(") depth += 1;
    else if (!quoted && text[index] === ")" && --depth === 0) return index;
  }
  return -1;
}

/** The conditions of the filters of a block, with the places in the query where that is known. */
export function conditionsOf(block: Block): { text: string; where: Place | null }[] {
  return block.steps
    .filter((step) => step.operation === "filter")
    .flatMap((step) => {
      const parts = conjuncts(step.text.slice("filter ".length));
      return parts.map((text, index) => ({
        text,
        where: parts.length === step.places.length ? (step.places[index] ?? null) : null,
      }));
    });
}

/** The name of a part of a UNION ALL: a text that the query gives it, such as 'Coast', or nothing. */
export function nameOfPart(block: Block): string | null {
  for (const part of spineOf(block)) {
    for (const step of part.steps) {
      const text = step.operation === "project" ? /'((?:[^']|'')+)'(?: AS |,|$)/.exec(step.text)?.[1] : undefined;
      if (text) return text.replaceAll("''", "'");
    }
  }
  return null;
}
