import type { Key, Texts } from "../i18n/index.ts";
import { conditionsOf, inputsOf, joinKey, offBy, originOf, readScan, type Block, type Model } from "./model.ts";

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

/** The tables of the smaller side of a join, or how many there are. */
export function sideName(block: Block, { t }: Texts): string {
  const tables = block.sides.flatMap((side) => side.tables);
  if (tables.length === 0) return "";
  return tables.length <= 2 ? tables.join(" ⋈ ") : t("step.tables", { n: tables.length });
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
      return t(block.kind === "top" ? "step.top" : "step.limit", { count: block.most ?? 0 });
    case "filter": {
      const condition = block.core.text.replace(/^filter /, "").replaceAll(/#\d+/g, "");
      return condition.length <= 24 ? condition : t("step.filter");
    }
    default:
      return t(`step.${block.kind}`);
  }
}

/** The title where there is no room for the names of several tables. */
export function shortTitle(block: Block, texts: Texts): string {
  const tables = block.sides.flatMap((side) => side.tables);
  if (block.kind !== "join" || tables.length < 2) return title(block, texts);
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
      const key = joinKey(block);
      return key ? t("detail.join", { key }) : t("detail.pairs");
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
    default:
      return block.core.text;
  }
}

/** "19.5× too few expected", or that it was as expected. */
export function verdict(block: Block, texts: Texts, length: "full" | "short" | "number" = "full"): string {
  const { t, factor } = texts;
  if (block.stopped) return t("mark.stopped");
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

function shares(texts: Texts, expected: number, came: number): { expected: string; came: string; many: boolean } {
  const many = expected > 1 || came > 1;
  const write = many ? texts.decimal : texts.percent;
  return { expected: write(expected), came: write(came), many };
}

/** Why there were as many rows as expected, or why not. */
export function explain(block: Block, texts: Texts): string {
  const { t, percent } = texts;
  const { came } = block;
  switch (block.kind) {
    case "scan": {
      const conditions = conditionsOf(block);
      if (block.stopped) return t("why.stopped");
      if (conditions.length === 0) return t("why.scan.all", { n: block.tableRows });
      const basis = block.steps.find((step) => step.operation === "filter")?.estimate.basis ?? "guess";
      const parts = [t(basisTexts[basis], { share: percent(block.expected / Math.max(1, block.tableRows)) })];
      if (came !== null) parts.push(t("why.scan.came", { came, all: block.tableRows }));
      const file = block.core.actual?.file;
      if (file && file.groupsSkipped > 0)
        parts.push(t("why.scan.skipped", { skipped: file.groupsSkipped, all: file.groupsSkipped + file.groupsRead }));
      return parts.join(" ");
    }
    case "join": {
      if (block.stopped) return t("why.stopped");
      const { spine } = block;
      if (!spine) return "";
      const expected = block.expected / Math.max(1, spine.expected);
      if (came === null || spine.came === null) {
        const { expected: share } = shares(texts, expected, expected);
        return t(expected > 1 ? "why.join.planned.many" : "why.join.planned", { share });
      }
      const [side] = block.sides;
      const share = shares(texts, expected, came / Math.max(1, spine.came));
      if (block.mark === "inherited") {
        const from = title(originOf(block), texts);
        return t(share.many ? "why.join.inherited.many" : "why.join.inherited", { ...pick(share), from });
      }
      if (block.mark === "own" && side?.table && side.came !== null && !share.many) {
        const part = side.came / Math.max(1, side.tableRows);
        if (part < 0.95) {
          return t("why.join.skew", {
            key: joinKey(block),
            rows: side.came,
            table: side.table,
            part: percent(part),
            share: share.came,
          });
        }
      }
      if (block.mark === "own") return t(share.many ? "why.join.own.many" : "why.join.own", pick(share));
      return t(share.many ? "why.join.fine.many" : "why.join.fine", pick(share));
    }
    case "aggregate":
    case "distinct":
      if (/^aggregate (?!.* by )/.test(block.core.text)) return t("why.group.one");
      if (came === null) return t("why.group.planned", { n: block.expected });
      return t(block.mark === "fine" ? "why.group.fine" : "why.group.wrong", { n: came, expected: block.expected });
    case "top":
      return t("why.top", { count: block.most ?? 0 });
    case "sort":
      return t("why.sort", { n: block.read ?? block.expected });
    case "limit":
      return t("why.limit", { n: block.most ?? 0 });
    case "union":
      return t("why.union", { n: inputsOf(block).length });
    case "filter": {
      const input = block.spine;
      if (came === null || !input?.came) return t("why.filter.planned", { n: block.expected });
      return t("why.filter", { came, all: input.came, expected: block.expected });
    }
    default:
      return "";
  }
}

const pick = ({ expected, came }: { expected: string; came: string }) => ({ expected, came });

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
  if (share >= 0.45 && share < 0.55) return t("head.half", values);
  if (share >= 0.55) return t("head.most", { ...values, share: wholePercent(share) });
  return t("head.part", { ...values, part: time(model.slowest.milliseconds) });
}

/** What a scan reads, for the list of stages. */
export function scanColumns(text: string): number {
  return readScan(text).columns.length;
}
