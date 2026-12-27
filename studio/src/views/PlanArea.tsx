import { useMemo, useState, type ReactNode, type Ref } from "react";
import { useTexts } from "../i18n/context.tsx";
import { isSimple, layoutLanes, layoutRoomy, type Level } from "../plan/layout.ts";
import type { Block, Model } from "../plan/model.ts";
import { PlanCanvas } from "../plan/PlanCanvas.tsx";
import { firstLevel, Viewport, type ViewportHandle } from "../plan/Viewport.tsx";
import { CoreSample, DashSample, Swatch, Triangle } from "../ui/marks.tsx";
import { useSize } from "../ui/useSize.ts";

/** From this width on there is room for names on the left and tables on the right. */
export const roomyFrom = 797;
/** Below this width one part is as wide as the screen. */
const narrowBelow = 620;

interface Props {
  model: Model;
  selected: number | null;
  onSelect: (block: Block) => void;
  /** Steps that get a frame together with the selected one. */
  framed?: ReadonlySet<number>;
  /** Free room at the top right, in pixels. */
  clear?: number;
  /** What stands in this room. */
  children?: ReactNode;
}

const nothing: ReadonlySet<number> = new Set();

/** A plan with one line of steps, and what its marks mean. */
export function RoomyPlan({ model, selected, onSelect, clear = 0, children }: Props) {
  const { t } = useTexts();
  const [frame, size] = useSize<HTMLDivElement>();
  const width = Math.min(1080, Math.max(roomyFrom, size?.width ?? 0));
  const height = Math.max(520, size?.height ?? 0);
  const layout = useMemo(() => layoutRoomy(model, { width, height, clear }), [model, width, height, clear]);
  return (
    <div className="flex h-full min-h-0 flex-col">
      <div ref={frame} className="min-h-0 flex-1 overflow-auto">
        {size && (
          <div className="relative mx-auto" style={{ width }}>
            <PlanCanvas
              model={model}
              layout={layout}
              detail="full"
              label={t("plan.label")}
              selected={selected}
              onSelect={onSelect}
            />
            {children}
          </div>
        )}
      </div>
      <Legend ran={model.ran} />
    </div>
  );
}

interface LargeProps extends Props {
  /** Null if there is nothing to say about the plan. */
  title: ReactNode;
  level: Level | null;
  onLevel: (level: Level) => void;
  folded: ReadonlySet<number>;
  onFolded: (folded: ReadonlySet<number>) => void;
  viewport?: Ref<ViewportHandle>;
  /** The page scrolls and not the plan. */
  flowing: boolean;
}

/** A plan with many steps: its parts can be folded, and it has three levels of detail. */
export function LargePlan(props: LargeProps) {
  const { model, selected, onSelect, framed = nothing, title, onLevel, folded, onFolded, viewport, flowing } = props;
  const { t } = useTexts();
  const [frame, size] = useSize<HTMLDivElement>();
  const narrow = size !== null && size.width < narrowBelow;
  const first = useMemo(() => (size ? firstLevel(model, size) : 0), [model, size]);
  const level = props.level ?? first;
  const parts = useMemo(
    () => layoutLanes(model, { level: 0, width: 400, height: 400, folded: nothing }).heads.map((head) => head.block),
    [model],
  );
  const anyOpen = parts.some((part) => !folded.has(part.id));
  const fold = (block: Block) => {
    const next = new Set(folded);
    if (!next.delete(block.id)) next.add(block.id);
    onFolded(next);
  };
  const oneLane = parts.length === 0;
  const names = { 0: "level.whole", 1: "level.times", 2: "level.rows" } as const;
  return (
    <div className="flex h-full min-h-0 flex-col">
      <div
        hidden={!title && parts.length === 0 && narrow}
        className="flex min-h-16 flex-wrap items-center gap-3 border-b border-rule px-5 py-2 max-wide:px-4 [&[hidden]]:hidden"
      >
        <div className="min-w-[240px] flex-1">{title}</div>
        {parts.length > 0 && (
          <button
            type="button"
            className="button button-small"
            onClick={() => {
              onFolded(anyOpen ? new Set(parts.map((part) => part.id)) : nothing);
            }}
          >
            {t(anyOpen ? "level.fold" : "level.open")}
          </button>
        )}
        {!narrow && (
          <div role="group" aria-label={t("level.label")} className="choice">
            <Step by={-1} level={level} onLevel={onLevel} label={t("level.out")} />
            <span aria-live="polite" className="w-[104px]">
              {t(names[level])}
            </span>
            <Step by={1} level={level} onLevel={onLevel} label={t("level.in")} />
          </div>
        )}
      </div>
      <div
        ref={frame}
        className="min-h-0 flex-1"
        style={flowing ? { height: narrow && oneLane ? "auto" : 560, flex: "none" } : undefined}
      >
        {size &&
          (narrow && oneLane ? (
            <div className="px-3">
              <NarrowPlan model={model} selected={selected} onSelect={onSelect} framed={framed} width={size.width - 24} />
            </div>
          ) : (
            <Viewport
              {...(viewport && { ref: viewport })}
              model={model}
              label={t("plan.label")}
              level={level}
              onLevel={onLevel}
              size={size}
              narrow={narrow}
              folded={folded}
              onFold={fold}
              selected={selected}
              onSelect={onSelect}
              framed={framed}
            />
          ))}
      </div>
      <Legend ran={model.ran} large />
    </div>
  );
}

function Step({ by, level, onLevel, label }: { by: 1 | -1; level: Level; onLevel: (level: Level) => void; label: string }) {
  const next = level + by;
  const off = next < 0 || next > 2;
  return (
    <button
      type="button"
      aria-label={label}
      aria-disabled={off}
      onClick={() => {
        if (!off) onLevel(next as Level);
      }}
    >
      {by > 0 ? "+" : "−"}
    </button>
  );
}

/** One line of steps on a small screen. The page scrolls, not the plan. */
function NarrowPlan({ model, selected, onSelect, framed, width }: Props & { width: number }) {
  const { t } = useTexts();
  const layout = useMemo(
    () => layoutLanes(model, { level: 2, width, height: 480, folded: nothing, narrow: true, margin: 0 }),
    [model, width],
  );
  return (
    <PlanCanvas
      model={model}
      layout={layout}
      detail={2}
      label={t("plan.label")}
      selected={selected}
      onSelect={onSelect}
      {...(framed && { framed })}
    />
  );
}

/** Whether a plan is drawn with room for words, in a place of this width. */
export const isRoomy = (model: Model, width: number) => width >= roomyFrom && isSimple(model);

export function Legend({ ran, large = false }: { ran: boolean; large?: boolean }) {
  const { t } = useTexts();
  const item = "flex items-center gap-2";
  return (
    <div className="flex flex-wrap items-center gap-x-6 gap-y-0.5 border-rule px-6 py-2 text-[13px] leading-5 text-second data-large:border-t max-wide:px-4" data-large={large || undefined}>
      {ran && !large && (
        <>
          <span>{t("legend.rows")}</span>
          <span className={item}>
            <Swatch colour="#a3a39d" />
            {t("legend.flow")}
          </span>
          <span className={item}>
            <CoreSample />
            {t("legend.wrong")}
          </span>
        </>
      )}
      {ran && (
        <span className={item}>
          <DashSample />
          {t("legend.thin")}
        </span>
      )}
      {ran && !large && (
        <span className={item}>
          <Swatch colour="#111" />
          {t("legend.step")}
        </span>
      )}
      {ran && large && (
        <>
          <span className={item}>
            <Triangle filled />
            {t("legend.own")}
          </span>
          <span className={item}>
            <Triangle filled={false} />
            {t("legend.inherited")}
          </span>
          <span className="max-wide:hidden">{t("legend.pan")}</span>
        </>
      )}
      {!ran && <span>{t("legend.waiting")}</span>}
      <a href="#/marks" className="py-0.5">
        {t("legend.more")}
      </a>
    </div>
  );
}

export function useLevel() {
  const [level, setLevel] = useState<Level | null>(null);
  const [folded, setFolded] = useState<ReadonlySet<number>>(nothing);
  return { level, setLevel, folded, setFolded };
}
