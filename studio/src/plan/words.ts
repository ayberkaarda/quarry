import type { Key, Texts } from "../i18n/index.ts";
import { conditionsOf, inputsOf, joinParts, offBy, originOf, wrongFrom, type Block, type Model } from "./model.ts";
import type { RowLimit } from "./types.ts";

/** Names and sentences for the blocks of a plan. All numbers come from the document of the engine. */

const joinTitles: Record<string, Key> = {
  "inner join": "step.join",
  "left join": "step.join.left",
  "full join": "step.join.full",
  "semi join": "step.join.semi",
  "anti join": "step.join.anti",
  "single join": "step.join.single",
  "mark join": "step.join.mark",
  "cross join": "step.join.cross",
};

/**
 * The tables that a join adds. For most joins that is the right side, whose rows are the partners. In an inner join both
 * sides are the same, and it is the one that is drawn at the side.
 */
function addedTables(block: Block): string[] {
  const same = block.core.operation === "inner join" || block.core.operation === "cross join";
  return same ? block.sides.flatMap((side) => side.tables) : (block.right?.tables ?? []);
}

/** These tables, or how many there are. */
export function sideName(block: Block, { t }: Texts): string {
  const tables = addedTables(block);
  if (tables.length === 0) return "";
  return tables.length <= 2 ? tables.join(" ⋈ ") : t("step.tables", { n: tables.length });
}

/** Which rows a limit lets through. */
export function limitTitle({ rows, offset }: RowLimit, sorted: boolean, { t }: Pick<Texts, "t">): string {
  if (rows === null) return t("step.skip", { n: offset });
  if (offset > 0 && rows > 0) return t("step.range", { n: rows, first: offset + 1, last: offset + rows });
  return t(sorted ? "step.top" : "step.limit", { count: rows });
}

export function title(block: Block, texts: Texts): string {
  const { t } = texts;
  switch (block.kind) {
    case "scan":
      return t("step.scan", { table: block.table ?? "" });
    case "join":
      return t(joinTitles[block.core.operation] ?? "step.join", { table: sideName(block, texts) });
    case "top":
    case "limit":
      return block.limit ? limitTitle(block.limit, block.kind === "top", texts) : t(`step.${block.kind}`, { count: "" });
    case "filter": {
      const condition = block.core.text.replace(/^filter /, "").replaceAll(/#\d+/g, "");
      return condition.length <= 24 ? condition : t("step.filter");
    }
    default:
      return t(`step.${block.kind}`);
  }
}

/** The title in the middle of a sentence. The names in it keep their letters. */
export const smallTitle = (block: Block, texts: Texts): string => title(block, { ...texts, t: texts.small });

/** The title where there is no room for the names of several tables. */
export function shortTitle(block: Block, texts: Texts): string {
  const tables = block.kind === "join" ? addedTables(block) : [];
  if (tables.length < 2) return title(block, texts);
  const { t } = texts;
  return t(joinTitles[block.core.operation] ?? "step.join", { table: t("step.tables", { n: tables.length }) });
}

/** The title for a narrow label. A long word at its end would be cut, and a join look like a scan. */
export function tightTitle(block: Block, texts: Texts): string {
  const { t } = texts;
  if (block.kind === "scan") return t("step.scan.tight", { table: block.table ?? "" });
  if (block.kind !== "join" || (joinTitles[block.core.operation] ?? "step.join") !== "step.join") return shortTitle(block, texts);
  return t("step.join.tight", { table: sideName(block, texts) });
}

/** The kind of a step in a sentence, such as "join". */
export const kindName = (block: Block, { t }: Texts): string => t(`kind.${block.kind}`);

/** What the block does it with, such as the columns of a join. */
export function subtitle(block: Block, texts: Texts): string {
  const { t } = texts;
  switch (block.kind) {
    case "scan": {
      const conditions = conditionsOf(block);
      return conditions.length > 0 ? conditions.map(({ text }) => text).join(" AND ") : t("detail.noFilter");
    }
    case "join": {
      const { key, condition } = joinParts(block);
      if (key) return t("detail.join", { key });
      if (condition) return t("detail.tested", { condition });
      // Whether there is any row at all needs no pairs.
      return t(["semi join", "anti join", "mark join", "single join"].includes(block.core.operation) ? "detail.noCondition" : "detail.pairs");
    }
    case "aggregate": {
      const keys = / by (.*)$/.exec(block.core.text)?.[1];
      return keys ? t("detail.by", { keys: keys.replaceAll(/#\d+/g, "") }) : t("detail.oneGroup");
    }
    case "distinct":
      return block.core.text.replace(/^distinct /, "");
    case "sort":
    case "top":
      return t("detail.by", { keys: block.core.text.replace(/^sort by /, "").replace(/, top \d+$/, "") });
    case "limit":
      return limitText(block.limit);
    case "filter":
      return block.core.text.replace(/^filter /, "").replaceAll(/#\d+/g, "");
    case "union":
      return "UNION ALL";
    case "row":
      return (block.steps[0]?.text ?? "").replace(/^(?:project|one row) ?/, "");
  }
}

/** A limit as the query writes it. */
const limitText = (limit: RowLimit | null) =>
  [limit?.rows != null ? `LIMIT ${limit.rows}` : "", limit?.offset ? `OFFSET ${limit.offset}` : ""].filter(Boolean).join(" ");

/** "19.5× too few expected", or that it was as expected. */
export function verdict(block: Block, texts: Texts, length: "full" | "short" | "number" = "full"): string {
  const { t, factor } = texts;
  if (block.ending !== "complete") return t(block.ending === "stopped" ? "mark.stopped" : "mark.notRun");
  if (block.mark === "fine") return t("mark.fine");
  const value = factor(offBy(block));
  if (length === "number") return value;
  if (block.mark === "inherited") return t("mark.inherited", { factor: value });
  if (length === "short") return t(block.ratio > 1 ? "mark.few.short" : "mark.many.short", { factor: value });
  return t(block.ratio > 1 ? "mark.few" : "mark.many", { factor: value });
}

/** All that is drawn about a step, for somebody who does not see it. */
export function spoken(block: Block, texts: Texts): string {
  const { t, time } = texts;
  const name = title(block, texts);
  if (block.came === null) return t("spoken.waiting", { name, expected: block.expected });
  return t("spoken.ran", {
    name,
    time: time(block.milliseconds),
    expected: block.expected,
    came: block.came,
    verdict: verdict(block, texts),
  });
}

const basisTexts = {
  counted: "why.scan.counted",
  "common values": "why.scan.common",
  histogram: "why.scan.histogram",
  "distinct values": "why.scan.distinct",
  sample: "why.scan.sample",
  spread: "why.scan.guess",
  guess: "why.scan.guess",
} as const satisfies Record<string, Key>;

/** Rows for each row of an input, as a share if there are fewer. */
function shares(texts: Texts, expected: number, came: number): { expected: string; came: string; many: boolean } {
  const many = expected > 1 || came > 1;
  const write = many ? texts.decimal : texts.percent;
  return { expected: write(expected), came: write(came), many };
}

/** What a block did with its rows, and why they were as many as expected or not. It says nothing that the plan does not prove. */
export function explain(block: Block, texts: Texts): string {
  const { t } = texts;
  if (block.ending === "stopped") return t("why.ended.early", { came: block.came ?? 0 });
  if (block.ending === "not run") return t("why.ended.before");
  if (block.empty)
    return block.kind === "union" ? t("why.noInputs") : t("why.noInput", { from: title(block.empty, texts) });
  const parts = sentencesFor(block, texts);
  if (block.mark === "inherited" && block.kind === "join")
    parts.push(t("why.inherited", { from: title(originOf(block), texts) }));
  return parts.join(" ");
}

function sentencesFor(block: Block, texts: Texts): string[] {
  const { t, percent } = texts;
  const { came, expected } = block;
  switch (block.kind) {
    case "scan": {
      const conditions = conditionsOf(block);
      if (conditions.length === 0) return [t("why.scan.all", { n: came ?? block.tableRows })];
      const basis = block.steps.find((step) => step.operation === "filter")?.estimate.basis ?? "guess";
      const parts = [t(basisTexts[basis], { share: percent(expected / Math.max(1, block.tableRows)) })];
      if (came !== null) parts.push(t("why.scan.came", { came, all: block.tableRows }));
      const file = block.core.actual?.file;
      if (file && file.groupsSkipped > 0)
        parts.push(t("why.scan.skipped", { skipped: file.groupsSkipped, all: file.groupsSkipped + file.groupsRead }));
      return parts;
    }
    case "join":
      return joinSentences(block, texts);
    case "aggregate":
    case "distinct": {
      const kind = block.kind === "distinct" ? "distinct" : "group";
      if (kind === "group" && /^aggregate (?!.* by )/.test(block.core.text)) return [t("why.group.one")];
      if (came === null) return [t(`why.${kind}.planned`, { n: expected })];
      return [t(block.mark === "fine" ? `why.${kind}.fine` : `why.${kind}.wrong`, { n: came, expected })];
    }
    case "top":
      return [t("why.top", { count: block.core.limit?.rows ?? 0 }), ...offsetSentence(block, texts)];
    case "sort":
      return [t("why.sort", { n: block.read ?? expected })];
    case "limit": {
      const rows = block.limit?.rows ?? null;
      const wanted = rows === null ? [] : [rows === 0 ? t("why.limit.none") : t("why.limit", { n: rows })];
      return [...wanted, ...offsetSentence(block, texts)];
    }
    case "union":
      return [t("why.union", { n: inputsOf(block).length })];
    case "filter": {
      const all = block.spine?.came ?? null;
      if (came === null || all === null) return [t("why.filter.planned", { n: expected })];
      return [t("why.filter", { came, all, expected })];
    }
    case "row":
      return [t("why.row")];
  }
}

const offsetSentence = (block: Block, { t }: Texts) =>
  block.limit && block.limit.offset > 0 ? [t("why.limit.offset", { n: block.limit.offset })] : [];

/** Each kind of join does something else with its left and its right rows, so each one has sentences of its own. */
function joinSentences(block: Block, texts: Texts): string[] {
  const { t, count } = texts;
  const { left, right, came, expected } = block;
  if (!left || !right) return [];
  const names = { left: inputName(left, right, texts), right: inputName(right, left, texts) };
  /** The rows of the left side that go on, of all of them. */
  const chosen = (key: "why.join.semi" | "why.join.anti" | "why.join.notIn") =>
    came === null || left.came === null
      ? t(`${key}.planned`, { ...names, expected, all: left.expected })
      : t(key, { ...names, came, expected, all: left.came });
  switch (block.core.operation) {
    case "cross join":
      return [t("why.join.cross", { left: count(left.came ?? left.expected), right: count(right.came ?? right.expected) })];
    case "left join": {
      const more = came !== null && left.came !== null && came > left.came;
      return [t("why.join.left", names), ...(more ? [t("why.join.left.more", { all: left.came ?? 0, came })] : [])];
    }
    case "full join":
      return [t("why.join.full", names)];
    case "semi join":
      return [chosen("why.join.semi")];
    case "anti join":
      return [chosen(joinParts(block).isIn ? "why.join.notIn" : "why.join.anti")];
    case "single join":
      return [t("why.join.single", names)];
    case "mark join":
      return [t("why.join.mark", names)];
    default:
      return [innerJoin(block, left, right, texts)];
  }
}

function innerJoin(block: Block, left: Block, right: Block, texts: Texts): string {
  const { t, percent } = texts;
  const { came, expected, spine } = block;
  const { key } = joinParts(block);
  if (!key) {
    if (came === null || left.came === null || right.came === null) return t("why.join.tested.planned", { expected });
    return t("why.join.tested", { pairs: left.came * right.came, came, expected });
  }
  if (!spine) return "";
  const from = title(spine, texts);
  const planned = expected / Math.max(1, spine.expected);
  if (came === null || spine.came === null) {
    const share = shares(texts, planned, planned);
    return t(share.many ? "why.join.inner.planned.many" : "why.join.inner.planned", { from, expected: share.expected });
  }
  const real = came / Math.max(1, spine.came);
  const share = shares(texts, planned, real);
  const [side] = block.sides;
  const evenly = block.core.estimate.conditions.every(({ basis }) => basis === "distinct values");
  // Few rows of a table that belong to many of the others: some keys come more often than others.
  if (block.mark === "own" && evenly && side?.table && side.came !== null && !share.many) {
    const part = side.came / Math.max(1, side.tableRows);
    if (part < 0.95 && real > part * wrongFrom)
      return t("why.join.skew", { key, rows: side.came, table: side.table, part: percent(part), share: share.came });
  }
  return t(share.many ? "why.join.inner.many" : "why.join.inner", { from, expected: share.expected, came: share.came });
}

/** The name of an input. Two scans of one table are told apart by the names that the query gives them. */
function inputName(block: Block, other: Block, texts: Texts): string {
  const name = title(block, texts);
  return block.alias && block.alias !== block.table && name === title(other, texts) ? `${name} AS ${block.alias}` : name;
}

/** A number as a word up to twelve, such as "five". */
export function word(count: number, { t, count: write }: Texts): string {
  return t("number.words").split(" ")[count - 1] ?? write(count);
}

export function capital(text: string, { language }: Texts): string {
  return text.charAt(0).toLocaleUpperCase(language) + text.slice(1);
}

/** Steps with the same name, the ones that took the most time first. */
export interface Group {
  name: string;
  blocks: Block[];
  milliseconds: number;
}

export function groupsOf(model: Model, texts: Texts): Group[] {
  const groups = new Map<string, Group>();
  for (const block of model.blocks) {
    const name = title(block, texts);
    const group = groups.get(name) ?? { name, blocks: [], milliseconds: 0 };
    group.blocks.push(block);
    group.milliseconds += block.milliseconds;
    groups.set(name, group);
  }
  return [...groups.values()].sort((a, b) => b.milliseconds - a.milliseconds);
}

/** A step that comes several times and took more in all than the slowest single one. */
function repeated(model: Model, texts: Texts): Group | null {
  const [group] = groupsOf(model, texts);
  return group && group.blocks.length > 1 && model.slowest && group.milliseconds > model.slowest.milliseconds ? group : null;
}

/** The step to look at first, which is the one that the headline speaks of. */
export function lead(model: Model, texts: Texts): Block {
  const group = repeated(model, texts);
  if (group) return group.blocks.reduce((most, block) => (block.milliseconds > most.milliseconds ? block : most));
  return model.slowest ?? model.root;
}

/** The one thing to know about a plan that has run. */
export function headline(model: Model, texts: Texts): string {
  const { t, time, count, wholePercent } = texts;
  if (!model.ran) return t("head.planned");
  const all = model.milliseconds;
  if (!model.slowest || all <= 0) return t("head.quick", { time: time(all) });
  const group = repeated(model, texts);
  if (group) {
    return t("head.repeated", {
      kind: kindName(lead(model, texts), texts),
      times: word(group.blocks.length, texts),
      part: all < 10 ? texts.milliseconds(group.milliseconds) : count(group.milliseconds),
      all: all < 10 ? time(all) : `${count(all)}\u00a0ms`,
    });
  }
  const share = model.slowest.milliseconds / all;
  const values = { all: time(all), kind: kindName(model.slowest, texts) };
  if (Math.abs(share - 0.5) <= 0.02) return t("head.half", values);
  if (share > 0.5) return t("head.most", { ...values, share: wholePercent(share) });
  return t("head.part", { ...values, part: time(model.slowest.milliseconds) });
}
