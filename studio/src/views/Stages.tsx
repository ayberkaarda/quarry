import { useMemo, useState } from "react";
import { useTexts } from "../i18n/context.tsx";
import type { PlanDocument, RuleName } from "../plan/types.ts";
import { withinLines } from "../plan/normalise.ts";
import {
  logicalPlan,
  physicalPlan,
  ruleName,
  ruleView,
  summaryOf,
  syntaxTree,
  type Arrow,
  type Chip,
  type TreeItem,
} from "../plan/stages.ts";
import { useStudioState } from "../state/context.tsx";
import { SqlLine } from "../ui/SqlText.tsx";
import { useSize } from "../ui/useSize.ts";
import { Before } from "./Before.tsx";

const lineHeight = 34;
const chipHeight = 26;
/** Where the columns are, without what a wider screen gives to the text. */
const columns = {
  tree: [388, 148],
  logical: [548, 130],
  before: [700, 206],
  after: [942, 206],
  physical: [1172, 152],
} as const;
const least = 1392;
/** More lines of a query, and more boxes in one column, are not drawn. Nobody could look at them, and the page would stop. */
export const mostLines = 2_000;
const mostBoxes = 4_000;

/** The way from the text to the plan that runs. */
export function StagesView() {
  const { run, file } = useStudioState();
  const own = run.is === "finished" ? (run.finished.plan ?? undefined) : undefined;
  const document = file?.document ?? own;
  if (!document) return <Before view="stages" />;
  return <Stages key={document.query} plan={document} />;
}

function Stages({ plan }: { plan: PlanDocument }) {
  const texts = useTexts();
  const { t, count } = texts;
  const lines = useMemo(() => plan.query.trimEnd().split("\n"), [plan]);
  const shownLines = useMemo(() => lines.slice(0, mostLines), [lines]);
  const document = useMemo(() => withinLines(plan, shownLines.length), [plan, shownLines]);
  const { rules } = document.decisions;
  const useful = rules.filter((rule) => rule.changes.length > 0 && rule.before && rule.after);
  const [chosen, choose] = useState<RuleName | null>(null);
  const rule =
    useful.find((one) => one.name === chosen) ?? useful.find((one) => one.name === "move-conditions") ?? useful[0];
  const view = useMemo(() => (rule ? ruleView(rule, document, texts) : null), [rule, document, texts]);
  const name = rule ? ruleName(rule.name, texts) : "";

  return (
    <main className="pt-3.5 pb-6">
      <div className="flex flex-wrap items-center gap-x-6 gap-y-3 px-6 max-wide:px-4">
        <h1 className="flex-1 text-[40px] leading-[42px]">{view?.headline ?? t("stage.head.nothing")}</h1>
        <div role="group" aria-label={t("stage.rules")} className="choice max-w-full overflow-x-auto">
          {useful.map((one) => (
            <button
              key={one.name}
              type="button"
              aria-pressed={one === rule}
              onClick={() => {
                choose(one.name);
              }}
            >
              {ruleName(one.name, texts)}
            </button>
          ))}
        </div>
      </div>
      <Lines document={document} lines={shownLines} view={view} name={name} />
      {lines.length > shownLines.length && (
        <p className="px-6 py-2 text-sm text-second max-wide:px-4">
          {t("stage.cut", { n: shownLines.length, all: lines.length })}
        </p>
      )}
      <div className="overflow-x-auto px-6 max-wide:px-4" tabIndex={0} role="region" aria-label={t("stage.list")}>
        <table className="w-full min-w-[720px] border-t-2 max-wide:min-w-0 table-fixed border-ink text-sm">
          <thead>
            <tr className="text-[13px] text-second">
              <th scope="col" className="w-[360px] px-2 py-1.5 max-wide:w-[30%] max-[560px]:px-1">
                {t("stage.rule")}
              </th>
              <th scope="col" className="w-[124px] px-2 max-wide:w-[84px] max-[560px]:px-1">
                {t("stage.result")}
              </th>
              <th scope="col" className="px-2">
                {t("stage.did")}
              </th>
            </tr>
          </thead>
          <tbody>
            {rules.map((one) => {
              const on = one === rule;
              const summary = summaryOf(one, document, texts);
              const cell = `px-2 py-1 align-top max-[560px]:px-1 ${on ? "border-y-2 border-ink" : "border-t border-rule"}`;
              return (
                <tr key={one.name} className={on ? "bg-selected font-semibold" : undefined}>
                  <th scope="row" className={`${cell} ${on ? "font-semibold" : "font-normal"}`}>
                    {ruleName(one.name, texts)}
                  </th>
                  <td className={cell}>
                    {!one.enabled
                      ? t("stage.off")
                      : one.changes.length === 0
                        ? t("stage.same")
                        : t("stage.changes", { n: one.changes.length })}
                  </td>
                  <td className={cell}>
                    {summary ?? <span lang="en">{one.changes.map((change) => `${change.text}.`).join(" ")}</span>}
                  </td>
                </tr>
              );
            })}
          </tbody>
        </table>
        <p className="mt-2 px-2 text-[13px] text-second">
          {t("stage.time", { time: texts.time(document.decisions.milliseconds), n: count(rules.length) })}
        </p>
      </div>
    </main>
  );
}

interface LinesProps {
  document: PlanDocument;
  lines: string[];
  view: ReturnType<typeof ruleView> | null;
  name: string;
}

/** One row for each line of the query, and one column for each stage. */
function Lines({ document, lines, view: whole, name }: LinesProps) {
  const texts = useTexts();
  const { t } = texts;
  const [frame, size] = useSize<HTMLDivElement>();
  const tree = useMemo(() => syntaxTree(document, texts).slice(0, mostBoxes), [document, texts]);
  const logical = useMemo(() => logicalPlan(document, texts).slice(0, mostBoxes), [document, texts]);
  const physical = useMemo(() => physicalPlan(document, texts), [document, texts]);
  const view = useMemo(
    () => whole && { ...whole, before: whole.before.slice(0, mostBoxes), after: whole.after.slice(0, mostBoxes) },
    [whole],
  );

  // A line with several boxes in one column is as high as all of them.
  const heights = useMemo(() => {
    const count = lines.map(() => 1);
    for (const chips of [logical, view?.before ?? [], view?.after ?? [], physical.chips, tree]) {
      const own = lines.map(() => 0);
      for (const chip of chips) if (!("span" in chip) || chip.span === 1) own[chip.row] = (own[chip.row] ?? 0) + 1;
      own.forEach((all, row) => (count[row] = Math.max(count[row] ?? 1, all)));
    }
    return count.map((all) => all * lineHeight);
  }, [lines, logical, physical, tree, view]);
  let total = 0;
  const tops = heights.map((height) => (total += height) - height);
  // On a small screen a part of the next column has to be seen, or nobody knows that there is one.
  const more = size && size.width < 700 ? -110 : Math.max(0, (size?.width ?? least) - 48 - least);
  const width = least + more;
  const place = (column: keyof typeof columns) => ({ left: columns[column][0] + more, width: columns[column][1] });

  const boxes = new Map<string, Placed>();
  const put = (chips: Chip[], column: keyof typeof columns, prefix: string) => {
    const used = new Map<number, number>();
    return chips.map((chip) => {
      const at = used.get(chip.row) ?? 0;
      used.set(chip.row, at + 1);
      const top = (tops[chip.row] ?? 0) + at * lineHeight + 4;
      const last = Math.min(lines.length - 1, chip.row + chip.span - 1);
      const height = chip.span === 1 ? chipHeight : (tops[last] ?? 0) + (heights[last] ?? 0) - top - 4;
      const placed = { chip, top, height, ...place(column) };
      boxes.set(prefix + chip.id, placed);
      return placed;
    });
  };
  const all = [
    ...put(logical, "logical", "logical-"),
    ...put(view?.before ?? [], "before", "before-"),
    ...put(view?.after ?? [], "after", "after-"),
    ...put(physical.chips, "physical", ""),
  ];
  // Where conditions were and nothing is left.
  const taken = new Set(view?.after.map((chip) => chip.row));
  const empty = view?.before.filter((chip) => chip.code && chip.changed && !taken.has(chip.row)).at(0);
  const heads: [number, number, string, string][] = [
    [32, 340, t("stage.text"), t("stage.textNote")],
    [place("tree").left, 150, t("stage.tree"), t("stage.treeNote")],
    [place("logical").left, 140, t("stage.logical"), t("stage.logicalNote")],
    [place("before").left, 220, t("stage.before"), name],
    [place("after").left, 220, t("stage.after"), name],
    [place("physical").left, 220, t("stage.physical"), t("stage.physicalNote")],
  ];

  return (
    <div
      ref={frame}
      role="region"
      aria-label={t("stage.region")}
      tabIndex={0}
      className="mt-3 overflow-x-auto px-6 max-wide:px-4"
    >
      <div className="relative" style={{ width }}>
        <div className="absolute inset-y-0 -left-6 bg-pane max-wide:-left-4" style={{ width: 400 + more }} />
        <div className="relative h-12">
          {heads.map(([left, wide, head, note]) => (
            <div key={head} className="absolute top-0" style={{ left, width: wide }}>
              <h2 className="text-xl leading-6">{head}</h2>
              <div className="truncate text-[13px] leading-[18px] text-second">{note}</div>
            </div>
          ))}
        </div>
        <div className="relative" style={{ height: total }}>
          {lines.map((line, row) => (
            <div
              key={row}
              className="absolute right-0 -left-6 flex border-t border-rule pl-6"
              style={{ top: tops[row], height: heights[row] }}
            >
              <div
                className="mono flex h-[33px] items-center overflow-hidden text-[12.5px] whitespace-pre"
                style={{ width: 366 + more }}
                title={line.trim()}
              >
                <span aria-hidden="true" className="mr-3 w-5 flex-none text-right text-second">
                  {row + 1}
                </span>
                <span>
                  <SqlLine text={line} />
                </span>
              </div>
            </div>
          ))}
          <Tree items={tree} tops={tops} left={place("tree").left} />
          {all.map(({ chip, ...box }, index) => (
            <div
              key={index}
              title={chip.text}
              className={`absolute flex items-center border px-2 text-sm leading-[22px] ${chip.span > 1 ? "whitespace-pre-line" : ""} ${chip.code ? "mono text-[13px]" : ""} ${chip.changed ? "border-2 border-ink bg-vermilion font-semibold" : "border-ink bg-white"} ${chip.order !== null && chip.span > 1 ? "items-start pt-px" : ""}`}
              style={box}
            >
              {chip.order !== null && <span className="w-5 flex-none font-semibold">{chip.order}</span>}
              <span className={chip.span > 1 ? "" : "truncate"}>{chip.text}</span>
            </div>
          ))}
          {empty && (
            <p
              className="absolute w-[206px] text-sm leading-[33px] text-second"
              style={{ left: place("after").left, top: tops[empty.row] }}
            >
              {t("stage.noFilter")}
            </p>
          )}
          <svg width={width} height={total} aria-hidden="true" className="pointer-events-none absolute top-0 left-0">
            <defs>
              <marker id="tip" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="8" markerHeight="8" markerUnits="userSpaceOnUse" orient="auto">
                <path d="M0 0L10 5L0 10z" fill="#111" />
              </marker>
            </defs>
            {[...(view?.arrows ?? [])].map((arrow) => (
              <path key={arrow.from + arrow.to} d={across(arrow, boxes)} fill="none" stroke="#111" strokeWidth="2" markerEnd="url(#tip)" />
            ))}
            {physical.arrows.map((arrow, index) => (
              <path
                key={arrow.from + arrow.to}
                d={around(arrow, boxes, index)}
                fill="none"
                stroke="#111"
                strokeWidth="1.8"
                markerEnd="url(#tip)"
              />
            ))}
          </svg>
        </div>
      </div>
    </div>
  );
}

interface Placed {
  chip: Chip;
  left: number;
  top: number;
  width: number;
  height: number;
}

/** From the box before to the box after. */
function across({ from, to }: Arrow, boxes: Map<string, Placed>): string {
  const [one, other] = [boxes.get(from), boxes.get(to)];
  if (!one || !other) return "";
  const [x1, x2] = [one.left + one.width, other.left];
  const y1 = one.top + Math.min(chipHeight, one.height) / 2;
  const y2 = other.top + Math.min(chipHeight, other.height) / 2;
  return y1 === y2 ? `M${x1} ${y1}H${x2 - 1}` : `M${x1} ${y1}C${x1 + 22} ${y1} ${x2 - 26} ${y2} ${x2 - 1} ${y2}`;
}

/** Around the right side of the physical plan, farther out for longer ways. */
function around({ from, to }: Arrow, boxes: Map<string, Placed>, index: number): string {
  const [one, other] = [boxes.get(from), boxes.get(to)];
  if (!one || !other) return "";
  const x = one.left + one.width;
  const down = other.top > one.top ? -1 : 1;
  const y1 = one.top + chipHeight / 2 - down * 3;
  const y2 = other.top + chipHeight / 2 + down * 3;
  const out = Math.min(60, 22 + Math.abs(y2 - y1) * 0.22 + (index % 3) * 5);
  return `M${x} ${y1}C${x + out} ${y1} ${x + out} ${y2} ${x + 1} ${y2}`;
}

/** The syntax tree, with each part in its line. The parts of a join are above it. */
function Tree({ items, tops, left }: { items: TreeItem[]; tops: number[]; left: number }) {
  const deepest = Math.max(0, ...items.map((item) => item.depth));
  const step = Math.min(20, 74 / Math.max(1, deepest));
  const used = new Map<number, number>();
  const placed = items.map((item) => {
    const at = used.get(item.row) ?? 0;
    used.set(item.row, at + 1);
    return { ...item, x: item.depth * step, y: (tops[item.row] ?? 0) + at * lineHeight + 17 };
  });
  const groups = new Map<string, typeof placed>();
  placed.forEach((item) => {
    const key = `${item.parent ?? "all"}-${item.depth}`;
    groups.set(key, [...(groups.get(key) ?? []), item]);
  });
  const width = 146;
  return (
    <>
      <svg width={width} height={(tops.at(-1) ?? 0) + 60} aria-hidden="true" className="absolute top-0" style={{ left }}>
        {[...groups.values()].map((group, index) => {
          const [first] = group;
          if (!first) return null;
          const parent = first.parent === null ? undefined : placed[first.parent];
          const ys = [...group.map((item) => item.y), ...(parent ? [parent.y + (parent.y > first.y ? -8 : 8)] : [])];
          // Conditions that AND has put together hang on the line of the query.
          const loose = !parent && first.depth > 0;
          const middle = group[Math.floor(group.length / 2)]?.y ?? first.y;
          const x = first.x + 0.75;
          return (
            <path
              key={index}
              d={`M${x} ${Math.min(...ys)}V${Math.max(...ys)}${group.map((item) => `M${x} ${item.y}h7`).join("")}${loose ? `M${x - step} ${middle}h${step}` : ""}`}
              fill="none"
              stroke="#77776f"
              strokeWidth="1.5"
            />
          );
        })}
      </svg>
      {placed.map((item, index) => (
        <div
          key={index}
          className="absolute truncate text-sm leading-5"
          style={{ left: left + item.x + 10, top: item.y - 10, width: width - item.x - 12 }}
          title={item.text}
        >
          {item.text}
        </div>
      ))}
    </>
  );
}
