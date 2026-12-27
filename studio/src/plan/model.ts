import type { Ending, Place, PlanDocument, RowLimit, Step } from "./types.ts";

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
  /** The two inputs of a join. The rows of the left one look for partners among those of the right one. */
  left: Block | null;
  right: Block | null;
  parent: Block | null;
  /** The tables below it, in the order of the plan. */
  tables: string[];
  /** Only for a scan. */
  table: string | null;
  /** The name of the table in its part of the query, only for a scan. */
  alias: string | null;
  /** The rows of the table, only for a scan. */
  tableRows: number;
  /** Only for a limit and a top: the rows that the query wants. */
  limit: RowLimit | null;
  /** Whether a limit above it had enough before it was at its end. */
  ending: Ending;
  /** The input without rows that left nothing to do for this block. */
  empty: Block | null;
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

/** What the text of a scan says. Only the tables of the plan show where a name with signs in it ends. */
export function readScan(text: string, plan: PlanDocument): { table: string; columns: string[] } {
  const known = plan.steps
    .flatMap(({ table }) => (table ? [{ ...table, begin: scanText(table) }] : []))
    .filter(({ begin }) => text === begin || text.startsWith(`${begin}: `))
    .sort((one, other) => other.begin.length - one.begin.length)[0];
  const colon = known ? known.begin.length : text.indexOf(": ");
  const names = text.slice("scan ".length, colon < 0 ? undefined : colon);
  return {
    table: known?.name ?? names.replace(/ AS .*$/, ""),
    columns: colon < 0 || colon >= text.length ? [] : text.slice(colon + 2).split(", "),
  };
}
const scanText = ({ name, alias }: { name: string; alias: string }) =>
  name === alias ? `scan ${name}` : `scan ${name} AS ${alias}`;

/** What the text of a limit says, for plans that have no more than texts. */
export function readLimit(text: string): RowLimit | null {
  const [, rows, none, offset] = /^(?:limit (\d+)|(no limit))(?: offset (\d+))?$/.exec(text) ?? [];
  if (rows === undefined && none === undefined) return null;
  return { rows: rows === undefined ? null : Number(rows), offset: Number(offset ?? 0) };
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
      if (sort?.operation === "sort" && sort.limit)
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
    const scan = kind === "scan" ? core.table : null;
    // The estimate knows nothing about an OFFSET or a LIMIT above, which takes rows away before they are computed.
    const given = ({ actual }: Step) => (actual ? actual.rows + actual.leftOut : 0);
    const came = first.actual ? given(first) : null;
    const block: Block = {
      id: first.id,
      kind,
      steps: chain,
      core,
      expected: first.estimate.rows,
      came,
      read: core.actual ? (sum(kind === "scan" ? [core.actual.rows] : inputsOf(core).map(given))) : null,
      milliseconds: sum(chain.map((step) => step.actual?.milliseconds ?? 0)),
      expectedMilliseconds: sum(chain.map((step) => step.estimate.milliseconds)),
      ratio: came === null ? 1 : Math.max(came, 1) / Math.max(first.estimate.rows, 1),
      mark: "fine",
      spine: null,
      sides: [],
      left: null,
      right: null,
      parent,
      tables: scan ? [scan.name] : [],
      table: scan?.name ?? null,
      alias: scan?.alias ?? null,
      tableRows: scan ? core.estimate.rows : 0,
      limit: chain.find((step) => step.operation === "limit")?.limit ?? null,
      ending: first.actual?.ending ?? "complete",
      empty: null,
    };
    for (const step of chain) byStep.set(step.id, block);
    const below = inputsOf(core).map((step) => build(step, block));
    if (kind === "join") {
      const inputOn = (side: Step["side"]) => below.find((input) => input.steps[0]?.side === side) ?? null;
      block.left = inputOn("left");
      block.right = inputOn("right");
    }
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
    if (document.measured) {
      block.empty = emptyInput(block);
      judge(block);
    }
    return block;
  }

  const [first] = steps;
  if (!first) throw new Error("a plan has at least one step");
  const root = build(first, null);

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

/** The input whose lack of rows alone makes this block have none, if there is one. */
function emptyInput(block: Block): Block | null {
  if (block.came !== 0 || block.ending !== "complete") return null;
  const inputs = inputsOf(block);
  const without = (input: Block | null) => input?.came === 0 && input.ending === "complete";
  if (block.kind !== "join") return inputs.every(without) ? (inputs[0] ?? null) : null;
  const { left, right } = block;
  if (block.core.operation === "full join") return without(left) && without(right) ? left : null;
  // Without rows on the right, these give the rows of the left or none at all. The others need the left one only.
  const needsBoth = ["inner join", "cross join", "semi join"].includes(block.core.operation);
  if (without(left)) return left;
  return needsBoth && without(right) ? right : null;
}

/** An error that comes from an input is not a mistake of this block, and what a limit has ended cannot be judged. */
function judge(block: Block): void {
  if (block.ending !== "complete" || factor(block.ratio) < wrongFrom) return;
  const wrong = inputsOf(block).filter((input) => input.mark !== "fine");
  const together = wrong.reduce((all, input) => all * input.ratio, 1);
  const explained = [together, ...wrong.map((input) => input.ratio)].some(
    (ratio) => ratio !== 1 && factor(block.ratio / ratio) < wrongFrom,
  );
  block.mark = block.empty || (wrong.length > 0 && explained) ? "inherited" : "own";
}

/** The block in which an error began that this one has inherited. */
export function originOf(block: Block): Block {
  if (block.empty) return originOf(block.empty);
  if (block.mark !== "inherited") return block;
  const [next] = inputsOf(block)
    .filter((input) => input.mark !== "fine")
    .sort((a, b) => offBy(b) - offBy(a));
  return next ? originOf(next) : block;
}

/** What a join compares. */
export interface JoinParts {
  /** The columns that a hash table finds, or the comparison of an IN, by one name if both sides have the same one. */
  key: string;
  /** Tested for each pair that the key has found, or for all pairs if there is none. */
  condition: string;
  /** Whether it is an IN, which does not know the answer if there is a NULL. */
  isIn: boolean;
}

export function joinParts(block: Block): JoinParts {
  const [, on = "", condition = "", member = ""] =
    /^[a-z]+ join(?: on (.*?))?(?: if (.*?))?(?: in (.*))?$/.exec(block.core.text) ?? [];
  const key = [on, member].filter(Boolean).join(" AND ");
  const names = key
    .split(" AND ")
    .map((part) => /^(?:[^ ]*\.)?([^ .]+) = (?:[^ ]*\.)?([^ .]+)$/.exec(part))
    .map((match) => (match && bare(match[1]) === bare(match[2]) ? bare(match[1]) : null));
  return { key: key && names.every((name) => name !== null) ? names.join(", ") : key, condition, isIn: member !== "" };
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
