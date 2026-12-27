import type { Key, Texts } from "../i18n/index.ts";
import { conjuncts, createModel, inputsOf, isJoin, joinParts, readLimit, readScan, type Block, type Model } from "./model.ts";
import type { Line, Place, PlanDocument, Rule, RuleName, SyntaxNode } from "./types.ts";
import { groupOf, renameTables, tableNames } from "./names.ts";
import { limitTitle, title } from "./words.ts";

/**
 * The way of a query from its text to the plan that runs, line by line: everything stands in the line of the query that
 * it comes from.
 */

/** A box in one column. */
export interface Chip {
  /** The same one before and after a rule. */
  id: string;
  /** Counted from 0. */
  row: number;
  /** How many lines it takes. */
  span: number;
  text: string;
  /** SQL and no words. */
  code: boolean;
  changed: boolean;
  /** The place in the order in which the plan runs. */
  order: number | null;
}

export interface TreeItem {
  row: number;
  depth: number;
  text: string;
  /** Its number in the list. Nothing for the parts of the query itself. */
  parent: number | null;
}

export interface Arrow {
  from: string;
  to: string;
}

const lastLine = (places: readonly Place[]) => Math.max(0, ...places.map((place) => place.line));

// ---- The syntax tree

const comparisons: Record<string, Key> = {
  "=": "syntax.equals",
  "<>": "syntax.differs",
  ">=": "syntax.atLeast",
  "<=": "syntax.atMost",
  ">": "syntax.more",
  "<": "syntax.less",
};
const signs: Record<string, string> = { "/": "÷", "*": "×", "-": "−" };

export function syntaxTree(document: PlanDocument, { t }: Texts): TreeItem[] {
  const nodes = document.syntax;
  const items: TreeItem[] = [];

  /** The direct parts of a node. */
  function partsOf(index: number): number[] {
    const depth = nodes[index]?.depth ?? 0;
    const parts: number[] = [];
    for (let at = index + 1; at < nodes.length; at += 1) {
      const node = nodes[at];
      if (!node || node.depth <= depth) break;
      if (node.depth === depth + 1) parts.push(at);
    }
    return parts;
  }
  const add = (node: SyntaxNode, depth: number, text: string, parent: number | null, line = node.where.line) =>
    items.push({ row: line - 1, depth, text, parent }) - 1;

  function short(index: number | undefined): string {
    const node = index === undefined ? undefined : nodes[index];
    if (!node || index === undefined) return "";
    const parts = partsOf(index);
    switch (node.kind) {
      case "column":
      case "all columns":
      case "subquery":
        return t(node.kind === "column" ? "syntax.column" : node.kind === "subquery" ? "syntax.subquery" : "syntax.all");
      case "text":
        return `'${node.text}'`;
      case "function":
        return node.text.replace(/\(.*$/, "").toLowerCase();
      case "cast":
        return short(parts[0]);
      case "case":
        return "case";
      case "operator": {
        const comparison = comparisons[node.text];
        if (comparison) return t(comparison);
        if (parts.length === 2 && node.text.length === 1)
          return `${short(parts[0])} ${signs[node.text] ?? node.text} ${short(parts[1])}`;
        return node.text.toLowerCase();
      }
      default:
        return node.text;
    }
  }

  /** Queries inside of an expression get their own branch. */
  function nested(index: number, depth: number, parent: number | null): void {
    for (const part of partsOf(index)) {
      const node = nodes[part];
      if (node?.kind === "query") visit(part, depth, parent);
      else nested(part, depth, parent);
    }
  }

  function condition(index: number, depth: number, parent: number | null): void {
    const node = nodes[index];
    if (!node) return;
    if (node.kind === "operator" && node.text === "AND") {
      for (const part of partsOf(index)) condition(part, depth, parent);
      return;
    }
    const own = add(node, depth, short(index), parent);
    if (node.kind === "operator" && node.text === "OR") {
      for (const part of partsOf(index)) condition(part, depth + 1, own);
    } else nested(index, depth + 1, own);
  }

  function visit(index: number, depth: number, parent: number | null): void {
    const node = nodes[index];
    if (!node) return;
    const parts = partsOf(index);
    switch (node.kind) {
      case "query":
      case "select":
      case "from":
        for (const part of parts) visit(part, depth, parent);
        return;
      case "result": {
        const own = add(node, depth, short(parts[0]), parent);
        for (const part of parts) nested(part, depth + 1, own);
        return;
      }
      case "with":
      case "subquery": {
        const own = add(node, depth, node.text || t("syntax.subquery"), parent);
        for (const part of parts) visit(part, depth + 1, own);
        return;
      }
      case "join": {
        const on = parts.map((part) => nodes[part]).find((part) => part?.kind === "on" || part?.kind === "using");
        const own = add(node, depth, t("syntax.join"), parent, on?.where.line ?? lastLine([node.where]));
        for (const part of parts) if (nodes[part] !== on) visit(part, depth + 1, own);
        return;
      }
      case "table":
        add(node, depth, node.text.replace(/ AS .*$/, ""), parent);
        return;
      case "where":
      case "having": {
        const [first] = parts;
        const several = first !== undefined && nodes[first]?.text === "AND";
        for (const part of parts) condition(part, several ? depth + 1 : depth, parent);
        return;
      }
      case "group by":
        for (const part of parts) {
          const key = nodes[part];
          if (key) add(key, depth, t("syntax.group"), parent);
        }
        return;
      case "order by":
        add(node, depth, t("syntax.sort"), parent);
        return;
      case "limit":
      case "offset":
        add(node, depth, t(node.kind === "limit" ? "syntax.limit" : "syntax.offset"), parent);
        return;
      default:
        nested(index, depth, parent);
    }
  }
  visit(0, 0, null);
  return items;
}

// ---- Plans

interface Shown {
  /** Conditions stand at the table that they filter. */
  conditions: boolean;
  /** How many columns a scan reads. */
  columns: Map<string, number> | null;
  /** Which join runs first. */
  order: boolean;
}

/** The boxes of a logical plan. */
function chipsOf(document: PlanDocument, lines: readonly Line[], shown: Shown, texts: Texts): Chip[] {
  const { t } = texts;
  const chips: Chip[] = [];
  const ranks = shown.order ? joinRanks(lines) : new Map<number, number>();
  const rowOf = (index: number): number => {
    for (let at = index; at < lines.length; at += 1) {
      const line = lastLine(lines[at]?.places ?? []);
      if (line > 0) return line - 1;
    }
    return 0;
  };
  const add = (id: string, row: number, text: string, code = false) =>
    chips.push({ id, row, span: 1, text, code, changed: false, order: null });
  const filtered = new Set<number>();

  lines.forEach((line, index) => {
    const row = rowOf(index);
    const [place] = line.places;
    const at = place?.begin ?? `l${line.depth}`;
    if (line.operation === "scan") {
      const { table, columns } = readScan(line.text, document);
      if (filtered.has(index) && shown.conditions) return;
      const all = shown.columns?.get(`scan${at}`);
      const read = columns.length;
      add(
        `scan${at}`,
        row,
        all === undefined
          ? t("step.scan", { table })
          : t(read === all ? "stage.allColumns" : "stage.columns", { table, n: read, all }),
      );
    } else if (line.operation === "filter") {
      let below = index + 1;
      while (["filter", "project"].includes(lines[below]?.operation ?? "")) below += 1;
      const isScan = lines[below]?.operation === "scan";
      if (isScan) filtered.add(below);
      if (isScan && !shown.conditions) return;
      const parts = conjuncts(line.text.slice("filter ".length));
      const known = parts.length === line.places.length;
      parts.forEach((text, part) => {
        const where = known ? line.places[part] : place;
        const own = where ? where.line - 1 : row;
        add(`if${where?.begin ?? part}`, isScan ? rowOf(below) : own, text.replaceAll(/DATE '([\d-]+)'/g, "$1"), true);
      });
    } else if (isJoin(line.operation)) {
      const rank = ranks.get(index);
      const name = t(line.operation === "inner join" ? "stage.join" : "stage.otherJoin", { kind: line.operation });
      add(`join${place?.begin ?? row}`, row, rank === undefined ? name : t("stage.runs", { name, rank: ordinal(rank, texts) }));
    } else if (line.operation === "aggregate") add(`group${at}`, row, t("step.aggregate"));
    else if (line.operation === "distinct") add(`distinct${at}`, row, t("step.distinct"));
    else if (line.operation === "sort") {
      // A column can have a name that ends like this, so the step that runs decides if it is there.
      const step = document.steps.find((one) => one.operation === "sort" && one.text === line.text);
      const top = step ? step.limit?.rows : /, top (\d+)$/.exec(line.text)?.[1];
      add(`sort${at}`, row, top == null ? t("step.sort") : t("step.top", { count: Number(top) }));
    } else if (line.operation === "limit") {
      const limit = readLimit(line.text);
      add(`limit${at}`, row, limit ? limitTitle(limit, false, texts) : line.text);
    } else if (line.operation === "union all") add(`union${row}`, row, t("step.union"));
  });
  return chips;
}

function ordinal(rank: number, { t, language }: Texts): string {
  const rule = new Intl.PluralRules(language, { type: "ordinal" }).select(rank);
  const key = rule === "one" || rule === "two" || rule === "few" ? rule : "other";
  return t(`ordinal.${key}`, { rank });
}

/** Which join is at its end first. The right input of a join comes before the left one, the parts of a union in their order. */
function joinRanks(lines: readonly Line[]): Map<number, number> {
  const ranks = new Map<number, number>();
  const visit = (index: number): void => {
    const depth = lines[index]?.depth ?? 0;
    const inputs: number[] = [];
    for (let at = index + 1; at < lines.length; at += 1) {
      const other = lines[at]?.depth ?? 0;
      if (other <= depth) break;
      if (other === depth + 1) inputs.push(at);
    }
    const joins = isJoin(lines[index]?.operation ?? "");
    for (const input of joins ? inputs.reverse() : inputs) visit(input);
    if (joins) ranks.set(index, ranks.size + 1);
  };
  visit(0);
  return ranks;
}

/** Conditions in neighbouring lines of the same step in one box. */
function together(chips: Chip[], { t }: Texts): Chip[] {
  const conditions = chips.filter((chip) => chip.id.startsWith("if"));
  const rows = conditions.map((chip) => chip.row).sort((a, b) => a - b);
  const [first] = rows;
  const inLine = rows.every((row, index) => row === (first ?? 0) + index);
  const free = chips.every((chip) => chip.id.startsWith("if") || !rows.includes(chip.row));
  if (conditions.length < 2 || !inLine || !free || first === undefined) return chips;
  const box: Chip = {
    id: "filter",
    row: first,
    span: rows.length,
    text: t("stage.filter", { n: rows.length }),
    code: false,
    changed: false,
    order: null,
  };
  return [...chips.filter((chip) => !chip.id.startsWith("if")), box];
}

export function logicalPlan(document: PlanDocument, texts: Texts): Chip[] {
  const shown = { conditions: true, columns: null, order: false };
  return together(chipsOf(document, document.decisions.written, shown, texts), texts);
}

/** The inputs in the order in which they are read: first the right one of a join, and the parts of a union one after the other. */
const inTurn = (block: Block): Block[] =>
  block.left && block.right ? [block.right, block.left] : [...inputsOf(block)].sort((a, b) => a.id - b.id);

/** The plan that runs, with the order in which its steps are at their end. */
export function physicalPlan(document: PlanDocument, texts: Texts): { chips: Chip[]; arrows: Arrow[]; model: Model } {
  const model = createModel(document);
  const chips: Chip[] = [];
  const arrows: Arrow[] = [];
  const visit = (block: Block): void => {
    for (const input of inTurn(block)) visit(input);
    if (block.kind === "row") return;
    const own = block.kind === "scan" ? block.core.places : block.steps.flatMap((step) => step.operation === "project" ? [] : step.places);
    const lines = own.map((place) => place.line).filter((line) => line > 0);
    const last = lines.length > 0 ? Math.max(...lines) : lastLine(inputsOf(block).flatMap((input) => input.core.places));
    const from = block.kind === "top" ? Math.min(...lines, last) : last;
    const spans = block.kind === "top" && last - from < 3;
    const id = `b${block.id}`;
    chips.push({
      id,
      row: Math.max(0, (spans ? from : last) - 1),
      span: spans ? last - from + 1 : 1,
      text: block.kind === "join" ? t(joinParts(block).key ? "stage.hashJoin" : "stage.join") : block.kind === "aggregate" ? t("stage.hashAggregate") : title(block, texts),
      code: false,
      changed: false,
      order: chips.length + 1,
    });
    for (const input of inputsOf(block)) if (input.kind === "join" || input.kind === "aggregate") arrows.push({ from: `b${input.id}`, to: id });
  };
  const { t } = texts;
  visit(model.root);
  return { chips, arrows, model };
}

export interface RuleView {
  rule: Rule;
  before: Chip[];
  after: Chip[];
  /** From a box before to the same one after. */
  arrows: Arrow[];
  headline: string;
}

/** What a rule did, as two plans and a sentence. */
export function ruleView(rule: Rule, document: PlanDocument, texts: Texts): RuleView {
  const lines = { before: rule.before ?? [], after: rule.after ?? [] };
  const prune = rule.name === "prune-columns";
  const columns = prune
    ? new Map(
        lines.before
          .filter((line) => line.operation === "scan")
          .map((line) => [`scan${line.places[0]?.begin ?? ""}`, readScan(line.text, document).columns.length]),
      )
    : null;
  const shown: Shown = {
    conditions: ["fold-constants", "common-conditions", "move-conditions"].includes(rule.name),
    columns,
    order: rule.name === "join-order",
  };
  const before = chipsOf(document, lines.before, shown, texts);
  const after = chipsOf(document, lines.after, shown, texts);
  const arrows: Arrow[] = [];
  if (rule.name === "top-rows") {
    // Sorting and stopping become one step.
    const limit = after.filter((chip) => chip.id.startsWith("limit"));
    for (const chip of after) {
      if (!chip.id.startsWith("sort")) continue;
      const below = limit.find((one) => one.row >= chip.row && one.row - chip.row < 3);
      if (below) chip.span = below.row - chip.row + 1;
      if (below) after.splice(after.indexOf(below), 1);
      const old = before.find((one) => one.id === chip.id);
      const oldLimit = before.find((one) => one.id === below?.id);
      if (oldLimit) oldLimit.changed = true;
      if (old && old.text !== chip.text) arrows.push({ from: `before-${old.id}`, to: `after-${chip.id}` });
      if (old && old.text !== chip.text) old.changed = chip.changed = true;
    }
  } else {
    for (const chip of after) {
      const old = before.find((one) => one.id === chip.id);
      if (old ? old.row === chip.row && old.text === chip.text : rule.name !== "common-conditions") continue;
      chip.changed = true;
      if (!old) continue;
      old.changed = true;
      arrows.push({ from: `before-${old.id}`, to: `after-${chip.id}` });
    }
  }
  return { rule, before, after, arrows, headline: headlineOf(rule, before, after, texts) };
}

const linesOf = (chips: readonly Chip[]) => [...new Set(chips.map((chip) => chip.row + 1))].sort((a, b) => a - b);

function headlineOf(rule: Rule, before: Chip[], after: Chip[], texts: Texts): string {
  const { t, list, name } = texts;
  const changed = linesOf(before.filter((chip) => chip.changed));
  const places = [...new Set(rule.changes.flatMap(({ where }) => (where ? [where.line] : [])))].sort((a, b) => a - b);
  const lines = changed.length > 0 ? changed : places;
  const values = { n: lines.length, lines: list(lines.map(name)) };
  if (lines.length === 0 || lines.length > 6) return ruleName(rule.name, texts);
  switch (rule.name) {
    case "fold-constants":
      return t("stage.head.fold", values);
    case "common-conditions":
      return t("stage.head.common", values);
    case "move-conditions": {
      const moved = before.filter((chip) => chip.changed && chip.code);
      return moved.length > 0 ? t("stage.head.move", values) : t("stage.head.keys", values);
    }
    case "prune-columns":
      return t("stage.head.prune", values);
    case "join-order": {
      const joins = before.filter((chip) => chip.changed && chip.id.startsWith("join"));
      const [one, other] = joins;
      const later = one && after.find((chip) => chip.id === one.id);
      if (joins.length === 2 && one && other && later) {
        const swapped = [one, other].sort((a, b) => a.row - b.row);
        return t("stage.head.overtakes", {
          first: name((swapped[1]?.row ?? 0) + 1),
          second: name((swapped[0]?.row ?? 0) + 1),
        });
      }
      return t("stage.head.order");
    }
    case "top-rows":
      return t("stage.head.top", values);
  }
}

export const ruleName = (name: RuleName, { t }: Texts) => t(`rule.${name}`);

/** What a rule did in one sentence, or null if only the engine has words for it. */
export function summaryOf(rule: Rule, document: PlanDocument, texts: Texts): string | null {
  const { t, list, name, count } = texts;
  if (!rule.enabled) return t("rule.off");
  if (rule.changes.length === 0) return t(`rule.${rule.name}.none`);
  const lines = (changes: Rule["changes"]) => {
    const all = [...new Set(changes.flatMap(({ where }) => (where ? [where.line] : [])))].sort((a, b) => a - b);
    return { n: all.length, lines: list(all.map(name)) };
  };
  const matching = (pattern: RegExp) => rule.changes.filter((change) => pattern.test(change.text));
  switch (rule.name) {
    case "fold-constants": {
      const last = rule.changes.at(-1);
      const [, from, to] = /^(.+) became (.+)$/.exec(last?.text ?? "") ?? [];
      if (!last?.where || !from || !to) return null;
      return t("rule.did.fold", { line: name(last.where.line), from, to });
    }
    case "move-conditions": {
      const keys = matching(/ is a key in the /);
      const moved = matching(/ to above the scan of /);
      if (keys.length + moved.length < rule.changes.length || lines(rule.changes).n === 0) return null;
      const parts: string[] = [];
      if (moved.length > 0) parts.push(t("rule.did.move", lines(moved)));
      if (keys.length > 0) parts.push(t("rule.did.keys", lines(keys)));
      return parts.join(" ");
    }
    case "prune-columns": {
      const numbers = rule.changes.map((change) => / reads (\d+) of (\d+) columns$/.exec(change.text));
      const sum = (index: number) => numbers.reduce((all, match) => all + Number(match?.[index] ?? 0), 0);
      return t("rule.did.prune", { n: rule.changes.length, read: sum(1), all: sum(2) });
    }
    case "join-order": {
      const [, from, to] = /^(.+) became (.+)$/.exec(rule.changes[0]?.text ?? "") ?? [];
      if (!from || !to) return null;
      const group = groupOf(document, to);
      const names = group ? tableNames(group) : new Map<string, string>();
      return t("rule.did.order", { from: renameTables(from, names), to: renameTables(to, names) });
    }
    case "top-rows": {
      const most = /first (\d+) rows/.exec(rule.changes[0]?.text ?? "")?.[1];
      return most ? t("rule.did.top", { most: count(Number(most)) }) : null;
    }
    default:
      return null;
  }
}
