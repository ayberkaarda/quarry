import type { ReactNode } from "react";
import { useTexts } from "../i18n/context.tsx";
import { colours, contrast, textOn, type Colour } from "../ui/colours.ts";
import { ArrowDown, ProgressMark, Triangle } from "../ui/marks.tsx";

/** What the signs, colours and sizes of the page mean, drawn with the same parts. */
export function MarksView() {
  const { t } = useTexts();
  return (
    <main className="px-6 pt-5 pb-12 max-wide:px-4">
      <div className="flex flex-wrap items-baseline gap-x-7 gap-y-1 pb-6">
        <h1>{t("marks.title")}</h1>
        <p className="text-base">{t("marks.text")}</p>
      </div>
      <section aria-labelledby="marks-states" className="border-t-2 border-ink pt-3">
        <h2 id="marks-states">{t("marks.states")}</h2>
        <ul className="mt-6 grid grid-cols-2 gap-x-5 gap-y-8 min-[700px]:grid-cols-3 min-[1100px]:grid-cols-6">
          {states.map(({ id, sample }) => (
            <li key={id}>
              <div className="flex h-[126px] items-center">{sample}</div>
              <b className="font-semibold">{t(`marks.${id}`)}</b>
              <p className="text-sm leading-[19px] text-second">{t(`marks.${id}.text`)}</p>
            </li>
          ))}
        </ul>
      </section>
      <section aria-labelledby="marks-colours" className="mt-9 border-t-2 border-ink pt-3">
        <h2 id="marks-colours">{t("marks.colours")}</h2>
        <ul className="mt-4 grid grid-cols-2 gap-x-5 gap-y-6 min-[700px]:grid-cols-3 min-[1100px]:grid-cols-6">
          {(Object.keys(colours) as Colour[]).map((name) => (
            <Sample key={name} name={name} />
          ))}
        </ul>
      </section>
      <div className="mt-9 grid gap-x-10 gap-y-9 min-[1100px]:grid-cols-2">
        <Type />
        <Controls />
      </div>
    </main>
  );
}

function Sample({ name }: { name: Colour }) {
  const { t, decimal } = useTexts();
  const colour = colours[name];
  const text = textOn(colour);
  const light = ["white", "pane", "selected"].includes(name);
  return (
    <li>
      <div
        className={`mono mb-1.5 flex h-13 items-center justify-between px-3 text-sm ${light ? "border border-ink" : ""}`}
        style={{ background: colour, color: text }}
      >
        <span>{colour}</span>
        <span>{decimal(Math.floor(contrast(text, colour) * 10) / 10)}:1</span>
      </div>
      <b className="font-semibold">{t(`colour.${name}`)}</b>
      <p className="text-sm leading-[19px] text-second">{t(`colour.${name}.text`)}</p>
    </li>
  );
}

/** Two steps and the edge between them. */
function Steps({ children, open = 0, note }: { children: ReactNode; open?: 0 | 1 | 2; note?: ReactNode }) {
  const step = (y: number, height: number, dashed: boolean) =>
    dashed ? (
      <rect x="1" y={y + 1} width="118" height={height - 2} fill="#fff" stroke="#111" strokeWidth="2" strokeDasharray="6 4" />
    ) : (
      <rect y={y} width="120" height={height} fill="#111" />
    );
  return (
    <span className="relative inline-block">
      <svg width="120" height="92" aria-hidden="true" className="overflow-visible">
        {children}
        {step(0, open > 0 ? 9 : 6, open > 0)}
        {step(open === 2 ? 83 : 76, open === 2 ? 9 : 16, open === 2)}
      </svg>
      {note && (
        <span className="absolute top-[32px] left-[90px] flex items-center gap-1 text-sm font-semibold">{note}</span>
      )}
    </span>
  );
}

const flow = (width: number, colour: string, core = 0) => (
  <>
    <rect x={60 - width / 2} y="0" width={width} height="90" fill={colour} />
    {core > 0 && <rect x={60 - core / 2} y="0" width={core} height="90" fill="#111" />}
  </>
);
const line = (x: number, colour: string, dash: string) => (
  <path d={`M${x} 0V90`} stroke={colour} strokeWidth="2" strokeDasharray={dash} />
);
const withMark = (is: "running" | "waiting" | "stopped", steps: ReactNode) => (
  <span className="flex flex-col gap-2">
    <ProgressMark is={is} />
    {steps}
  </span>
);

const states = [
  { id: "fine", sample: <Steps>{flow(36, "#a3a39d")}</Steps> },
  {
    id: "own",
    sample: (
      <Steps
        note={
          <>
            <Triangle filled /> 19.5×
          </>
        }
      >
        {flow(48, "#ff4a1c", 2.5)}
      </Steps>
    ),
  },
  {
    id: "inherited",
    sample: (
      <Steps
        note={
          <>
            <Triangle filled={false} /> 18.8×
          </>
        }
      >
        {flow(16, "#ff4a1c", 1.4)}
      </Steps>
    ),
  },
  {
    id: "many",
    sample: (
      <Steps
        note={
          <>
            <Triangle filled down /> 9.0×
          </>
        }
      >
        {flow(4, "#a3a39d")}
        {line(44, "#111", "6 4")}
        {line(76, "#111", "6 4")}
      </Steps>
    ),
  },
  {
    id: "thin",
    sample: <Steps note={<span className="mono font-normal">1,260</span>}>{line(60, "#77776f", "6 4")}</Steps>,
  },
  {
    id: "slowest",
    sample: (
      <span className="display flex h-[88px] w-[120px] items-center justify-center bg-ink text-[28px] font-extrabold text-white">
        17.75 ms
      </span>
    ),
  },
  {
    id: "selected",
    sample: (
      <span className="flex h-[58px] w-32 flex-col justify-center border-2 border-ink bg-selected px-2 text-sm leading-[19px]">
        <b className="font-semibold">Join tracks</b>
        <span className="mono">17.75 ms</span>
      </span>
    ),
  },
  { id: "running", sample: withMark("running", <Steps open={2}>{line(60, "#77776f", "2 4")}</Steps>) },
  { id: "waiting", sample: withMark("waiting", <Steps open={2}>{line(60, "#77776f", "2 4")}</Steps>) },
  { id: "cancelled", sample: withMark("stopped", <Steps open={2}>{line(60, "#77776f", "2 4")}</Steps>) },
  {
    id: "spilled",
    sample: (
      <span className="flex gap-2">
        <span className="h-[78px] w-[54px] bg-ink" />
        <span className="flex h-[78px] w-[54px] items-center justify-center border-2 border-ink">
          <ArrowDown />
        </span>
      </span>
    ),
  },
  {
    id: "folded",
    sample: (
      <span className="flex h-[100px] w-[72px] flex-col items-center justify-center bg-ink text-white">
        <span className="display text-2xl leading-6 font-extrabold">90.26</span>
        <span className="text-sm">+11</span>
      </span>
    ),
  },
] as const;

function Type() {
  const { t } = useTexts();
  const lines: [string, string, string, string][] = [
    ["Sofia Sans Condensed 800", "46 / 48", "display text-[46px] leading-[48px] font-extrabold", t("marks.sample.head")],
    ["Sofia Sans Condensed 800", "40 / 42", "display text-[40px] leading-[42px] font-extrabold", t("marks.sample.view")],
    ["Sofia Sans Condensed 700", "24 / 26", "display text-2xl leading-[26px] font-bold", t("marks.sample.section")],
    ["Instrument Sans 400", "15 / 21", "", t("marks.sample.text")],
    ["Instrument Sans 600", "14 / 19", "text-sm font-semibold", t("marks.sample.label")],
    ["Spline Sans Mono 400", "13.5 / 22", "mono text-[13.5px]", "WHERE t.release_year = 2026"],
    ["Spline Sans Mono 400", "13 / 17", "mono text-[13px]", "25,451 → 496,598"],
  ];
  return (
    <section aria-labelledby="marks-type" className="min-w-0 border-t-2 border-ink pt-3">
      <h2 id="marks-type">{t("marks.type")}</h2>
      <dl className="mt-3">
        {lines.map(([font, size, className, sample]) => (
          <div key={font + size} className="flex items-baseline gap-x-6 border-b border-rule py-3 max-[560px]:flex-col">
            <dt className="w-[168px] flex-none text-[13px] leading-[17px] text-second">
              {font}
              <br />
              <span className="mono">{size}</span>
            </dt>
            <dd className={className}>{sample}</dd>
          </div>
        ))}
      </dl>
      <p className="mt-3 text-[13px] text-second">{t("marks.fonts")}</p>
    </section>
  );
}

/** Only pictures of the controls, so nothing in here can be used. */
function Controls() {
  const { t } = useTexts();
  const controls: [string, ReactNode][] = [
    ["marks.main", <span key="0" className="button button-main">{t("run.run")}</span>],
    ["marks.over", <span key="1" className="button button-main bg-vermilion-over!">{t("run.run")}</span>],
    ["marks.off", <span key="2" className="button px-6.5!" aria-disabled="true">{t("run.run")}</span>],
    ["marks.next", <span key="3" className="button button-next">{t("nav.why")}</span>],
    ["marks.other", <span key="4" className="button">{t("nav.csv")}</span>],
    ["marks.focus", <span key="5" className="button outline-3 outline-offset-2 outline-focus">{t("nav.csv")}</span>],
    [
      "marks.choice",
      <span key="6" className="choice inline-flex">
        <span>{t("stage.before")}</span>
        <span aria-pressed="true">{t("stage.after")}</span>
      </span>,
    ],
    ["marks.field", <span key="7" className="field mono inline-flex items-center pr-12!">requests</span>],
  ];
  return (
    <section aria-labelledby="marks-controls" className="min-w-0 border-t-2 border-ink pt-3">
      <h2 id="marks-controls">{t("marks.controls")}</h2>
      <ul className="mt-5 grid grid-cols-2 gap-x-6 gap-y-5 min-[700px]:grid-cols-4 min-[1100px]:max-[1280px]:grid-cols-3">
        {controls.map(([key, control]) => (
          <li key={key}>
            <div inert className="mb-1.5">
              {control}
            </div>
            <span className="text-[13px] text-second">{t(key as "marks.main")}</span>
          </li>
        ))}
      </ul>
      <p className="mt-5 text-sm">{t("marks.rules")}</p>
    </section>
  );
}
