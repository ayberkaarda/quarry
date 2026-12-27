import { useEffect, useImperativeHandle, useLayoutEffect, useMemo, useRef, type PointerEvent, type Ref } from "react";
import { lanes, layoutLanes, type Layout, type Level } from "./layout.ts";
import type { Block, Model } from "./model.ts";
import { PlanCanvas } from "./PlanCanvas.tsx";

export interface ViewportHandle {
  /** Scrolls until a block and what is below it can be seen. */
  show(block: Block): void;
}

interface Props {
  ref?: Ref<ViewportHandle>;
  model: Model;
  label: string;
  level: Level;
  onLevel: (level: Level) => void;
  size: { width: number; height: number };
  narrow: boolean;
  folded: ReadonlySet<number>;
  onFold: (block: Block) => void;
  selected: number | null;
  onSelect: (block: Block) => void;
  framed: ReadonlySet<number>;
}

/**
 * One zoom goes through all three levels. What counts is how wide a part is on the screen: where the next level has
 * the same width as this one, the words of the next level appear. Going back happens a little later, so that nothing
 * flickers at the border.
 */
const nearer: Record<Level, number> = { 0: 264, 1: 386, 2: Infinity };
const farther: Record<Level, number> = { 0: 0, 1: 240, 2: 360 };
const largest = 2;

interface Anchor {
  /** A block, and where on the screen its top left corner has to stay. */
  block: number | null;
  left: number;
  top: number;
}

/** A plan that is larger than the screen. Scrolling and dragging pan it, a pinch or Ctrl and the wheel zoom it. */
export function Viewport(props: Props) {
  const { ref, model, label, level, onLevel, size, narrow, folded, onFold, selected, onSelect, framed } = props;
  const frame = useRef<HTMLDivElement>(null);
  const sizer = useRef<HTMLDivElement>(null);
  const layer = useRef<HTMLDivElement>(null);
  const layout = useMemo(
    () => {
      const margin = narrow ? 14 : 20;
      return layoutLanes(model, { level, width: size.width - 2 * margin, height: size.height, folded, narrow, margin });
    },
    [model, level, size.width, size.height, folded, narrow],
  );
  const fit = narrow ? 1 : Math.max(0.35, Math.min(1, size.width / layout.width, size.height / layout.height));
  const base = level === 0 ? fit : 1;
  /** The zoom does not go through React, because it changes with every frame. */
  const zoom = useRef({ scale: base, wanted: null as number | null, anchor: null as Anchor | null });

  const apply = (current: Layout, scale: number) => {
    zoom.current.scale = scale;
    if (!sizer.current || !layer.current) return;
    sizer.current.style.width = `${current.width * scale}px`;
    sizer.current.style.height = `${current.height * scale}px`;
    layer.current.style.transform = scale === 1 ? "" : `scale(${scale})`;
  };

  // After a new level or a fold: the zoom that belongs to it, and the same block at the same place.
  useLayoutEffect(() => {
    const { wanted, anchor } = zoom.current;
    apply(layout, wanted ?? base);
    zoom.current.wanted = null;
    zoom.current.anchor = null;
    const box = frame.current;
    if (!anchor || !box) return;
    const bar = layout.shapes.find((shape) => shape.block.id === anchor.block)?.bar;
    if (!bar) return;
    box.scrollLeft = bar.x * zoom.current.scale - anchor.left;
    box.scrollTop = bar.y * zoom.current.scale - anchor.top;
  }, [layout, base]);

  useEffect(() => {
    const box = frame.current;
    if (!box || narrow) return;
    let request = 0;
    let turn = 0;
    let point = { x: 0, y: 0 };
    const draw = () => {
      request = 0;
      const { scale } = zoom.current;
      const next = Math.min(largest, Math.max(Math.min(fit, 1), scale * Math.exp(-turn * 0.006)));
      turn = 0;
      if (next === scale) return;
      const wide = lanes[level].width * next;
      const other = wide > nearer[level] ? level + 1 : wide < farther[level] ? level - 1 : level;
      const at = { x: box.scrollLeft + point.x, y: box.scrollTop + point.y };
      if (other !== level) {
        const nearest = nearestBlock(layout, at.x / scale, at.y / scale);
        zoom.current.wanted = wide / lanes[other as Level].width;
        zoom.current.anchor = nearest && {
          block: nearest.block.id,
          left: nearest.bar.x * scale - box.scrollLeft,
          top: nearest.bar.y * scale - box.scrollTop,
        };
        onLevel(other as Level);
        return;
      }
      apply(layout, next);
      box.scrollLeft = (at.x * next) / scale - point.x;
      box.scrollTop = (at.y * next) / scale - point.y;
    };
    const onWheel = (event: WheelEvent) => {
      if (!event.ctrlKey && !event.metaKey) return;
      event.preventDefault();
      const bounds = box.getBoundingClientRect();
      point = { x: event.clientX - bounds.left, y: event.clientY - bounds.top };
      turn += Math.max(-60, Math.min(60, event.deltaY * (event.deltaMode === 1 ? 16 : 1)));
      request ||= requestAnimationFrame(draw);
    };
    box.addEventListener("wheel", onWheel, { passive: false });
    return () => {
      box.removeEventListener("wheel", onWheel);
      cancelAnimationFrame(request);
    };
  }, [layout, level, narrow, fit, onLevel]);

  useImperativeHandle(ref, () => ({
    show(block) {
      const box = frame.current;
      const head = layout.heads.find((one) => one.block === block);
      const bar = layout.shapes.find((shape) => shape.block === block)?.bar;
      if (!box || !bar) return;
      const { scale } = zoom.current;
      box.scrollLeft = (head?.x ?? bar.x) * scale - 8;
      box.scrollTop = (head?.y ?? bar.y) * scale - 8;
    },
  }));

  const drag = useRef<{ x: number; y: number; left: number; top: number; moved: boolean } | null>(null);
  function onPointerDown(event: PointerEvent<HTMLDivElement>) {
    if (event.pointerType !== "mouse" || event.button !== 0) return;
    const { scrollLeft: left, scrollTop: top } = event.currentTarget;
    drag.current = { x: event.clientX, y: event.clientY, left, top, moved: false };
  }
  function onPointerMove(event: PointerEvent<HTMLDivElement>) {
    const from = drag.current;
    if (!from || event.buttons === 0) return;
    const [x, y] = [event.clientX - from.x, event.clientY - from.y];
    if (!from.moved && Math.hypot(x, y) < 4) return;
    if (!from.moved) event.currentTarget.setPointerCapture(event.pointerId);
    from.moved = true;
    event.currentTarget.scrollLeft = from.left - x;
    event.currentTarget.scrollTop = from.top - y;
  }

  return (
    <div
      ref={frame}
      data-viewport=""
      className="relative h-full w-full overflow-auto overscroll-contain bg-white"
      onPointerDown={onPointerDown}
      onPointerMove={onPointerMove}
      onClickCapture={(event) => {
        // The click at the end of a drag does not mean the step below the pointer.
        if (drag.current?.moved) event.stopPropagation();
        drag.current = null;
      }}
    >
      <div ref={sizer} className="overflow-hidden">
        <div ref={layer} className="origin-top-left">
          <PlanCanvas
            model={model}
            layout={layout}
            detail={narrow ? 2 : level}
            label={label}
            folded={folded}
            onFold={onFold}
            selected={selected}
            onSelect={onSelect}
            framed={framed}
          />
        </div>
      </div>
    </div>
  );
}

function nearestBlock(layout: Layout, x: number, y: number) {
  let best: Layout["shapes"][number] | null = null;
  let least = Infinity;
  for (const shape of layout.shapes) {
    const { bar } = shape;
    const far = Math.hypot(bar.x + bar.width / 2 - x, bar.y + bar.height / 2 - y);
    if (far < least) [best, least] = [shape, far];
  }
  return best;
}

/** The level with the most words that still fits, so that a small plan is not shown from far away. */
export function firstLevel(model: Model, size: { width: number; height: number }): Level {
  for (const level of [2, 1] as const) {
    const layout = layoutLanes(model, { level, ...size, folded: new Set() });
    if (layout.width <= size.width && layout.height <= size.height * 1.4) return level;
  }
  return 0;
}
