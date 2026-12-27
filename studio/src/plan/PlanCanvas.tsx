import { Fragment, memo, useMemo, type KeyboardEvent } from "react";
import type { Texts } from "../i18n/index.ts";
import { useTexts } from "../i18n/context.tsx";
import { Chevron, Triangle } from "../ui/marks.tsx";
import { thinBelow, type Edge, type Layout, type Level, type Shape } from "./layout.ts";
import { below, inputsOf, nameOfPart, type Block, type Model } from "./model.ts";
import { lead, spoken, shortTitle, tightTitle, title, verdict } from "./words.ts";

/** How much is written next to a step. "full" is the plan with one line of steps. */
export type Detail = Level | "full" | "pair";

interface Props {
  model: Model;
  layout: Layout;
  detail: Detail;
  label: string;
  selected?: number | null;
  onSelect?: (block: Block) => void;
  folded?: ReadonlySet<number>;
  onFold?: (block: Block) => void;
  /** Steps with the same name as the selected one get a frame. */
  framed?: ReadonlySet<number>;
}

/** The plan as a drawing for the eyes and as a tree for the keyboard and for screen readers. */
export const PlanCanvas = memo(function PlanCanvas(props: Props) {
  const { model, layout, detail, label, selected = null, onSelect, folded, onFold, framed } = props;
  const texts = useTexts();
  const shown = useMemo(() => walk(model.root, folded), [model, folded]);
  const shapes = useMemo(() => new Map(layout.shapes.map((shape) => [shape.block, shape])), [layout]);
  const current = shown.find(({ block }) => block.id === selected) ?? shown[0];

  function onKeyDown(event: KeyboardEvent<HTMLDivElement>) {
    const id = (event.target as HTMLElement).dataset["step"];
    const focused = shown.find(({ block }) => String(block.id) === id);
    if (!focused || event.ctrlKey || event.metaKey || event.altKey) return;
    const at = shown.indexOf(focused);
    const { block } = focused;
    const isFolded = folded?.has(block.id) ?? false;
    let next: Block | null | undefined;
    switch (event.key) {
      case "ArrowDown":
        next = shown[at + 1]?.block;
        break;
      case "ArrowUp":
        next = shown[at - 1]?.block;
        break;
      case "ArrowRight":
        if (isFolded) onFold?.(block);
        else next = block.spine ?? block.sides[0];
        break;
      case "ArrowLeft":
        if (!isFolded && onFold && layout.heads.some((head) => head.block === block)) onFold(block);
        else next = block.parent;
        break;
      case "Home":
        next = shown[0]?.block;
        break;
      case "End":
        next = shown.at(-1)?.block;
        break;
      default:
        return;
    }
    event.preventDefault();
    if (!next) return;
    onSelect?.(next);
    event.currentTarget.querySelector<HTMLElement>(`[data-step="${next.id}"]`)?.focus();
  }

  const size = { width: layout.width, height: layout.height };
  return (
    <div className="relative" style={size} data-plan={model.blocks.length}>
      <Drawing layout={layout} model={model} detail={detail} framed={framed} onSelect={onSelect} texts={texts} />
      <div role={onSelect ? "tree" : "list"} aria-label={label} onKeyDown={onSelect ? onKeyDown : undefined}>
        {shown.map(({ block, level, of, at }) => {
          const shape = shapes.get(block);
          if (!shape) return null;
          const { x, y, width, height, side } = shape.label;
          const isSelected = block.id === selected;
          const strong = detail === "full" && isSelected ? "bg-selected outline-2 outline-ink" : "";
          const foldable = layout.heads.some((head) => head.block === block);
          const box = { left: x, top: y, width, height };
          const aligned = `absolute flex flex-col justify-center ${side === "left" ? "items-end text-right" : "items-start text-left"} ${detail === "full" ? "px-2" : ""}`;
          // The name of the item says more than there is room for, so what is seen is a drawing next to it.
          return (
            <Fragment key={block.id}>
              <div
                data-step={block.id}
                role={onSelect ? "treeitem" : "listitem"}
                aria-label={spoken(block, texts)}
                {...(onSelect && {
                  "aria-level": level,
                  "aria-setsize": of,
                  "aria-posinset": at,
                  "aria-selected": isSelected,
                  tabIndex: block === current?.block ? 0 : -1,
                  onClick: () => {
                    onSelect(block);
                  },
                })}
                {...(foldable && { "aria-expanded": !(folded?.has(block.id) ?? false) })}
                className={`peer absolute focus-visible:z-10 focus-visible:outline-3 focus-visible:outline-focus ${onSelect ? "cursor-pointer" : ""} ${strong}`}
                style={box}
              />
              <div aria-hidden="true" className={`${aligned} pointer-events-none peer-hover:[&_[data-name]]:underline`} style={box}>
                <Label shape={shape} detail={detail} model={model} />
              </div>
            </Fragment>
          );
        })}
      </div>
      {layout.heads.map(({ block, x, y, folded: closed }, index) => (
        <button
          key={block.id}
          type="button"
          tabIndex={-1}
          aria-hidden="true"
          onClick={() => onFold?.(block)}
          className="absolute flex h-9 max-w-[180px] items-center gap-2 border border-ink bg-white px-2.5 text-sm font-semibold"
          style={{ left: x, top: y }}
        >
          <Chevron open={!closed} />
          <span className="truncate">{partName(block, index, texts)}</span>
        </button>
      ))}
      {detail === "pair" && <EdgeNumbers layout={layout} />}
    </div>
  );
});

/** The name of a part that can be folded. */
export function partName(block: Block, index: number, texts: Texts): string {
  const name = nameOfPart(block);
  if (name) return name;
  if (block.parent?.kind === "union") return texts.t("part.number", { n: index + 1 });
  return title(block, texts);
}

interface Shown {
  block: Block;
  level: number;
  /** Its place among the inputs of the same step. */
  at: number;
  of: number;
}

/** The blocks that can be seen, in the order of the tree. */
function walk(root: Block, folded: ReadonlySet<number> | undefined): Shown[] {
  const shown: Shown[] = [];
  const visit = (block: Block, level: number, at: number, of: number) => {
    shown.push({ block, level, at, of });
    if (folded?.has(block.id)) return;
    const inputs = inputsOf(block);
    inputs.forEach((input, index) => {
      visit(input, level + 1, index + 1, inputs.length);
    });
  };
  visit(root, 1, 1, 1);
  return shown;
}

function Label({ shape, detail, model }: { shape: Shape; detail: Detail; model: Model }) {
  const texts = useTexts();
  const { t, count, milliseconds, time } = texts;
  const { block, form } = shape;
  const name = detail === 0 || detail === 1 ? tightTitle(block, texts) : title(block, texts);
  const wrong = block.mark !== "fine";
  const own = block.mark === "own";
  const timed = model.ran && block.ending !== "not run";
  const mark = wrong && (
    <span className={`flex items-center gap-1.5 text-[13px] leading-[17px] ${own ? "font-bold" : ""}`}>
      <Triangle filled={own} down={block.ratio < 1} />
      <span className="truncate">{verdict(block, texts, detail === 0 ? "number" : detail === 1 ? "short" : "full")}</span>
    </span>
  );
  const rows =
    block.came === null ? (
      <span className="text-second">{t("rows.expected", { n: block.expected })}</span>
    ) : (
      <>
        <span className="text-second">{count(block.expected)} →</span> {count(block.came)}
      </>
    );

  if (detail === "full") {
    return (
      <>
        <span className="max-w-full truncate text-[15px] leading-[18px]">
          <b data-name="" className="font-semibold">{name}</b>
          {timed && <span className="mono ml-2 text-[13px]">{time(block.milliseconds)}</span>}
        </span>
        <span className="mono text-[13px] leading-[17px]">{rows}</span>
        {model.ran &&
          (mark || <span className="text-[13px] leading-[17px] text-second">{verdict(block, texts)}</span>)}
        {!model.ran && <span className="text-[13px] leading-[17px] text-second">{t("step.planned")}</span>}
      </>
    );
  }
  if (detail === "pair") {
    return (
      <>
        <span
          className={`max-w-full truncate leading-[18px] ${form === "bar" ? "text-sm font-semibold" : "text-sm"}`}
        >
          {form === "bar" ? (shape.label.width < 130 ? tightTitle : shortTitle)(block, texts) : block.tables.join(" ⋈ ")}
        </span>
        {model.ran && (form === "bar" || inputsOf(block).length > 0) && (
          <span className="mono text-[13px] leading-[17px]">{time(subtreeTime(block, form))}</span>
        )}
      </>
    );
  }
  if (form === "stub") {
    if (detail === 0) return null;
    return (
      <>
        <span className="max-w-full truncate text-[13px] leading-[17px]">
          {block.tables.join(", ")}
        </span>
        {detail === 2 && <span className="mono text-[13px] leading-[17px]">{count(block.came ?? block.expected)}</span>}
      </>
    );
  }
  if (form === "rail") {
    return (
      <span className="text-[13px] leading-5">
        {name}
        <span className="mono ml-2">{t("rows", { n: block.came ?? block.expected })}</span>
      </span>
    );
  }
  if (form === "post") {
    const all = below(block);
    const errors = all.filter((part) => part.mark === "own").length;
    if (errors === 0) return null;
    return (
      <span className="flex items-center gap-1.5 whitespace-nowrap text-[13px] font-bold">
        <Triangle filled />
        {t("part.wrong", { n: errors })}
      </span>
    );
  }
  return (
    <>
      <span
        className={`max-w-full truncate leading-[18px] ${detail === 0 ? "text-[13px]" : "text-sm"} ${own ? "font-bold" : ""}`}
      >
        <span data-name="">{name}</span>
        {detail > 0 && timed && (
          <span className="mono ml-2 text-[13px] font-normal">{milliseconds(block.milliseconds)}</span>
        )}
      </span>
      {detail === 2 && <span className="mono text-[13px] leading-[17px]">{rows}</span>}
      {mark}
      {detail > 0 && model.ran && block.ending !== "complete" && (
        <span className="text-[13px] leading-[17px] text-second">{verdict(block, texts)}</span>
      )}
    </>
  );
}

const subtreeTime = (block: Block, form: Shape["form"]) =>
  form === "bar" ? block.milliseconds : below(block).reduce((all, part) => all + part.milliseconds, 0);

/** The numbers next to the edges of two plans that are compared. */
function EdgeNumbers({ layout }: { layout: Layout }) {
  const texts = useTexts();
  return (
    <div aria-hidden="true">
      {layout.edges
        .filter(({ middle, block }) => middle.x > 0 && block.kind !== "scan")
        .map(({ block, middle, width }) => (
          <div
            key={block.id}
            className="absolute text-[13px] leading-[17px]"
            style={{ left: middle.x + Math.max(26, width / 2 + 14), top: middle.y - 17, width: 170 }}
          >
            <div className="mono">
              {block.came === null ? (
                <span className="text-second">{texts.t("rows.expected", { n: block.expected })}</span>
              ) : (
                <>
                  <span className="text-second">{texts.count(block.expected)} →</span> {texts.count(block.came)}
                </>
              )}
            </div>
            {block.mark !== "fine" && (
              <div className={`flex items-center gap-1.5 ${block.mark === "own" ? "font-bold" : ""}`}>
                <Triangle filled={block.mark === "own"} down={block.ratio < 1} />
                {verdict(block, texts, "short")}
              </div>
            )}
          </div>
        ))}
    </div>
  );
}

interface DrawingProps {
  layout: Layout;
  model: Model;
  detail: Detail;
  framed: ReadonlySet<number> | undefined;
  onSelect: ((block: Block) => void) | undefined;
  texts: Texts;
}

const Drawing = memo(function Drawing({ layout, model, detail, framed, onSelect, texts }: DrawingProps) {
  const { shapes, edges, width, height } = layout;
  const speaks = useMemo(() => title(lead(model, texts), texts), [model, texts]);
  return (
    <svg width={width} height={height} aria-hidden="true" className="absolute inset-0">
      {edges.map((edge) => (
        <EdgeLine key={edge.block.id} edge={edge} ran={model.ran} />
      ))}
      {shapes.map(({ block, form, bar }) => (
        <g key={block.id} onClick={onSelect && (() => {
          onSelect(block);
        })} className={onSelect && "cursor-pointer"}>
          {framed?.has(block.id) && form !== "rail" && (
            <rect
              x={bar.x - 4}
              y={bar.y - 4}
              width={bar.width + 8}
              height={bar.height + 8}
              fill="none"
              stroke="#111"
              strokeWidth="2"
            />
          )}
          {model.ran ? (
            <rect {...bar} fill="#111" />
          ) : (
            <rect
              x={bar.x + 1}
              y={bar.y + 1}
              width={Math.max(1, bar.width - 2)}
              height={Math.max(1, bar.height - 2)}
              fill="#fff"
              stroke="#111"
              strokeWidth="2"
              strokeDasharray={bar.width > 10 ? "6 4" : undefined}
            />
          )}
          {model.ran && <BarText block={block} form={form} bar={bar} model={model} detail={detail} texts={texts} speaks={speaks} />}
        </g>
      ))}
    </svg>
  );
});

function BarText({
  block,
  form,
  bar,
  model,
  detail,
  texts,
  speaks,
}: Pick<Shape, "block" | "form" | "bar"> & Pick<DrawingProps, "model" | "detail" | "texts"> & { speaks: string }) {
  const { t, time, milliseconds } = texts;
  const x = bar.x + bar.width / 2;
  const y = bar.y + bar.height / 2;
  const text = { x, textAnchor: "middle" as const, fill: "#fff", className: "display" };
  const small = { ...text, className: "font-sans" };
  if (form === "post") {
    const all = below(block);
    const spent = all.reduce((sum, part) => sum + part.milliseconds, 0);
    return (
      <>
        <text {...text} y={y - 2} fontSize="22" fontWeight="800">
          {milliseconds(spent)}
        </text>
        <text {...small} y={y + 17} fontSize="13">
          {t("part.steps", { n: all.length })}
        </text>
      </>
    );
  }
  // The step of the headline says its time itself, in each part of the plan, and so does the slowest one.
  const slow = block === model.slowest || title(block, texts) === speaks;
  if (detail === "pair" || form !== "bar" || !slow || bar.height < 40) return null;
  if (detail === 0) {
    return (
      <text {...text} y={y + 8} fontSize="22" fontWeight="800">
        {milliseconds(block.milliseconds)}
      </text>
    );
  }
  const slowest = block === model.slowest;
  return (
    <>
      <text {...text} y={slowest ? y + 5 : y + 9} fontSize={detail === "full" ? 32 : 24} fontWeight="800">
        {detail === "full" ? time(block.milliseconds) : milliseconds(block.milliseconds)}
      </text>
      {slowest && (
        <text {...small} y={y + 25} fontSize="13">
          {t("step.slowest")}
        </text>
      )}
    </>
  );
}

function EdgeLine({ edge, ran }: { edge: Edge; ran: boolean }) {
  const { block, path, width, expected, outline } = edge;
  if (!ran) return <path d={path} fill="none" stroke="#77776f" strokeWidth="2" strokeDasharray="2 5" />;
  const wrong = block.mark !== "fine";
  const tooMany = wrong && block.ratio < 1;
  const colour = wrong && !tooMany ? "#ff4a1c" : width < thinBelow ? "#77776f" : "#a3a39d";
  return (
    <>
      {outline?.map((line) => (
        <path key={line} d={line} fill="none" stroke="#111" strokeWidth="2" strokeDasharray="6 4" />
      ))}
      {width < thinBelow ? (
        <path d={path} fill="none" stroke={colour} strokeWidth="2" strokeDasharray="6 4" />
      ) : (
        <path d={path} fill="none" stroke={colour} strokeWidth={width} />
      )}
      {wrong && !tooMany && width >= 3 && (
        <path d={path} fill="none" stroke="#111" strokeWidth={Math.max(0.8, Math.min(expected, width / 2))} />
      )}
    </>
  );
}

