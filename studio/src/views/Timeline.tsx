import { useMemo, useRef, useState } from "react";
import { useTexts } from "../i18n/context.tsx";
import { translateMessage } from "../i18n/messages.ts";
import { createModel, type Model } from "../plan/model.ts";
import { flowsOf, ticks, type Flow } from "../plan/pipelines.ts";
import { capital, word } from "../plan/words.ts";
import { useStudio, useStudioState } from "../state/context.tsx";
import { useSize } from "../ui/useSize.ts";
import { examples } from "./examples.ts";

/** Who worked when: the workers of a file from the command line, and the one worker of this tab. */
export function TimelineView() {
  const { file, run, fileError } = useStudioState();
  const studio = useStudio();
  const texts = useTexts();
  const { t, time, count } = texts;
  const native = useMemo(() => (file ? createModel(file.document) : null), [file]);
  const own = run.is === "finished" ? run.finished.measurement?.plan : undefined;
  const tab = useMemo(() => (own ? createModel(own) : null), [own]);
  const tabFlows = useMemo(() => (tab ? flowsOf(tab, texts) : []), [tab, texts]);
  const nativeFlows = useMemo(() => (native?.ran ? flowsOf(native, texts) : null), [native, texts]);
  const flows = nativeFlows ?? tabFlows;
  const [chosen, choose] = useState<number | null>(null);
  const longest = flows.reduce<Flow | null>((most, flow) => (flow.work > (most?.work ?? -1) ? flow : most), null);
  const selected = flows.find((flow) => flow.id === chosen) ?? longest;
  const measured = native?.document.measured;
  const same = own && file && own.query.replaceAll(/\s+/g, " ").trim() === file.document.query.replaceAll(/\s+/g, " ").trim();
  const threads = measured?.threads ?? 1;

  const head = measured
    ? t(threads === 1 ? "timeline.one" : "timeline.many", {
        n: threads,
        workers: capital(word(threads, texts), texts),
        time: time(measured.milliseconds),
      }) + (same && own.measured ? t("timeline.andTab", { time: texts.milliseconds(own.measured.milliseconds) }) : "")
    : own?.measured
      ? t("timeline.tab", { time: time(own.measured.milliseconds) })
      : t("timeline.none");

  return (
    <main className="px-6 pt-5 pb-8 max-wide:px-4">
      <h1>{head}</h1>
      <div className="mt-4 grid grid-cols-[minmax(0,1fr)] gap-x-10 gap-y-6 min-[1100px]:grid-cols-[minmax(0,932fr)_minmax(0,420fr)]">
        {flows.length > 0 ? (
          <Flows flows={flows} selected={selected} onSelect={choose} />
        ) : (
          <p className="border-t-2 border-ink pt-3">{t("timeline.nothing")}</p>
        )}
        <section aria-label={t("timeline.file")} className="border-t-2 border-ink pt-2.5 max-[1099px]:order-first">
          {file && measured ? (
            <>
              <h2 className="truncate text-[22px]" title={file.name}>
                {file.name}
              </h2>
              <p className="mt-1.5 text-pretty">
                {t(threads === 1 ? "timeline.aboutOne" : "timeline.about", { n: threads })}{" "}
                {selected && threads > 1 && t("timeline.morsels", { name: selected.name, n: selected.morsels, workers: count(selected.workers) })}
              </p>
              <div className="mt-3 flex flex-wrap gap-3">
                <button type="button" className="button button-small" onClick={studio.closeFile}>
                  {t("timeline.close")}
                </button>
                <a href="#/studio" className="button button-small">
                  {t("timeline.plan")}
                </a>
              </div>
            </>
          ) : (
            <OpenFile />
          )}
          {fileError && (
            <div role="alert" className="mt-3 border-2 border-dashed border-ink px-3 py-2 text-sm">
              <b>{t("timeline.wrongFile")}</b>{" "}
              <span lang={translateMessage(fileError.message, texts).language}>
                {translateMessage(fileError.message, texts).text}
              </span>
            </div>
          )}
        </section>
      </div>
      {native && measured && (
        <Lanes model={native} flows={flows} selected={selected} label={t("timeline.lanes", { n: threads })} />
      )}
      {tab && (
        <section aria-label={t("timeline.thisTab")} className="mt-6 border-t-2 border-ink pt-2.5">
          <div className="flex flex-wrap items-baseline gap-x-3.5">
            <h2 className="text-[22px]">{t("timeline.thisTab")}</h2>
            <span className="text-sm text-second">{t("timeline.why")}</span>
          </div>
          <Lanes
            model={tab}
            flows={tabFlows}
            selected={tabFlows.find((flow) => flow.name === selected?.name) ?? null}
            label={t("timeline.thisTab")}
            tab
          />
        </section>
      )}
    </main>
  );
}

/** Two ways to open a file: one that came with the page, and one of the visitor. */
function OpenFile() {
  const studio = useStudio();
  const { t } = useTexts();
  const input = useRef<HTMLInputElement>(null);
  return (
    <>
      <h2 className="text-[22px]">{t("timeline.open")}</h2>
      <p className="mt-1.5 text-pretty">{t("timeline.noFile")}</p>
      <code className="mono mt-2 block overflow-x-auto bg-pane px-3 py-2 text-[13px] whitespace-nowrap" tabIndex={0}>
        quarry -c &quot;EXPLAIN (ANALYZE, FORMAT JSON) …&quot; &gt; plan.json
      </code>
      <div className="mt-3 flex flex-wrap gap-3">
        <button type="button" className="button button-small button-next" onClick={() => input.current?.click()}>
          {t("timeline.choose")}
        </button>
        <input
          ref={input}
          type="file"
          accept=".json,.trace,application/json"
          aria-label={t("timeline.choose")}
          tabIndex={-1}
          className="sr-only"
          onChange={(event) => {
            const [file] = event.target.files ?? [];
            if (file) void studio.openFile(file);
            event.target.value = "";
          }}
        />
        {examples.map((example) => (
          <button
            key={example.id}
            type="button"
            className="button button-small"
            onClick={() => void studio.openExample(example)}
          >
            {t(`example.${example.id}`)}
          </button>
        ))}
      </div>
    </>
  );
}

function Flows({ flows, selected, onSelect }: { flows: Flow[]; selected: Flow | null; onSelect: (id: number) => void }) {
  const { t, count, milliseconds } = useTexts();
  const number = "mono px-2 text-right text-sm border-t border-rule";
  const head = "px-2 py-2 text-right text-[13px] text-second";
  return (
    <div className="overflow-x-auto" tabIndex={0} role="region" aria-label={t("flow.title")}>
      <table className="w-full min-w-[560px] border-t-2 max-[560px]:min-w-[500px] border-ink">
        <thead>
          <tr>
            <th scope="col" className={`${head} w-[152px] text-left! max-[560px]:w-[104px]`}>
              {t("flow.name")}
            </th>
            <th scope="col" className={`${head} pl-3! text-left!`}>
              {t("flow.steps")}
            </th>
            <th scope="col" className={head}>
              {t("flow.workers")}
            </th>
            <th scope="col" className={head}>
              {t("flow.morsels")}
            </th>
            <th scope="col" className={head}>
              {t("flow.work")}
            </th>
            <th scope="col" className={head}>
              {t("flow.passed")}
            </th>
          </tr>
        </thead>
        <tbody>
          {flows.map((flow) => {
            const on = flow === selected;
            return (
              <tr key={flow.id} className={on ? "bg-selected" : undefined}>
                <th scope="row" className="border-t border-rule p-0">
                  <button
                    type="button"
                    aria-pressed={on}
                    className="h-[34px] w-full max-w-[152px] truncate px-2 text-left text-sm font-medium aria-pressed:font-bold aria-pressed:outline-2 aria-pressed:-outline-offset-2 aria-pressed:outline-ink"
                    onClick={() => {
                      onSelect(flow.id);
                    }}
                  >
                    {flow.name}
                  </button>
                </th>
                <td className="border-t border-rule pl-3 text-sm">{flow.steps.join(", ")}</td>
                <td className={number}>{count(flow.workers)}</td>
                <td className={number}>{count(flow.morsels)}</td>
                <td className={number}>{milliseconds(flow.work)}</td>
                <td className={number}>{milliseconds(flow.end - flow.begin)}</td>
              </tr>
            );
          })}
        </tbody>
      </table>
    </div>
  );
}

const rowHeight = 38;
/** The command line can have 1,024 threads, and a file can say any number. */
export const mostLanes = 64;
const barHeight = 26;

/** The bars of a worker in pixels. Neighbours that are too narrow to tell apart are one bar. */
function barsOf(flow: Flow, worker: number, x: (at: number) => number): { from: number; to: number }[] {
  const bars: { from: number; to: number }[] = [];
  const slices = flow.slices.filter((slice) => slice.worker === worker).sort((a, b) => a.begin - b.begin);
  for (const slice of slices) {
    const [from, to] = [x(slice.begin), x(slice.end)];
    const before = bars.at(-1);
    if (before && from - before.to < 3 && (to - from < 5 || before.to - before.from < 5)) before.to = to;
    else bars.push({ from, to });
  }
  return bars.map(({ from, to }) => ({ from, to: Math.max(from + 0.6, to - 1.4) }));
}

/** One line for each worker, and a bar for each morsel or for neighbours that are too narrow to tell apart. */
function Lanes(props: { model: Model; flows: Flow[]; selected: Flow | null; label: string; tab?: boolean }) {
  const { model, flows, selected, label, tab = false } = props;
  const texts = useTexts();
  const { t, milliseconds, decimal } = texts;
  const [frame, size] = useSize<HTMLDivElement>();
  const measured = model.document.measured;
  if (!measured) return null;
  const workers = tab ? 1 : Math.min(measured.threads, mostLanes);
  const all = measured.milliseconds;
  const width = size?.width ?? 0;
  const axis = all * 1.03;
  const x = (at: number) => (at / axis) * width;
  const marks = ticks(all, width < 500 ? 4 : 8);
  const path = (flow: Flow, worker: number) =>
    barsOf(flow, worker, x)
      .map(({ from, to }) => `M${from.toFixed(1)} 0H${to.toFixed(1)}v${barHeight}H${from.toFixed(1)}z`)
      .join("");
  const lastOf = (worker: number) =>
    Math.max(0, ...flows.flatMap((flow) => flow.slices.filter((slice) => slice.worker === worker).map((slice) => slice.end)));

  return (
    <figure aria-label={label} className="mt-6">
      <div className="relative ml-[130px] max-wide:ml-[84px]">
        <div ref={frame} className="relative">
          <svg width={width} height={workers * rowHeight} aria-hidden="true" className="block overflow-visible">
            {marks.map((mark) => (
              <path key={mark} d={`M${x(mark)} 0V${workers * rowHeight}`} stroke="#dcdcd8" />
            ))}
            {Array.from({ length: workers }, (_, worker) => (
              <g key={worker} transform={`translate(0 ${worker * rowHeight + (rowHeight - barHeight) / 2})`}>
                {flows.map((flow) => {
                  const on = flow === selected;
                  return (
                    <path
                      key={flow.id}
                      d={path(flow, worker)}
                      fill={on ? "#111" : "#dcdcd8"}
                      stroke={on ? "none" : "#111"}
                      strokeWidth={on ? 0 : 0.8}
                    />
                  );
                })}
                {tab && (
                  <svg y="1" width={width} height={barHeight - 2}>
                    {flows
                    .filter((flow) => x(flow.end - flow.begin) > 120)
                    .map((flow) => {
                      const on = flow === selected;
                      const at = { x: x(flow.begin) + 10, y: 17, fontSize: 14 };
                      const words = (
                        <>
                          {flow.name}{" "}
                          <tspan fontFamily="var(--font-mono)" fontWeight={on ? 600 : 400}>
                            {milliseconds(flow.work)}
                          </tspan>
                        </>
                      );
                      // First a ground for the text, so that no line between two morsels runs through it.
                      return (
                        <g key={flow.id}>
                          <text {...at} stroke={on ? "#111" : "#dcdcd8"} strokeWidth="14">
                            {words}
                          </text>
                          <text {...at} fill={on ? "#fff" : "#111"}>
                            {words}
                          </text>
                        </g>
                      );
                    })}
                  </svg>
                )}
                {!tab && x(all - lastOf(worker)) > 110 && (
                  <text x={x(lastOf(worker)) + 10} y={18} fontSize="13" fill="#4a4a46">
                    {t("timeline.idle")}
                  </text>
                )}
              </g>
            ))}
            <path d={`M${x(all)} -6V${workers * rowHeight + 2}`} stroke="#111" strokeWidth="2" />
          </svg>
          {Array.from({ length: workers }, (_, worker) => (
            <div
              key={worker}
              className={`absolute right-0 left-[-130px] flex items-center text-sm max-wide:left-[-84px] ${tab ? "" : "border-t border-rule"} -z-10`}
              style={{ top: worker * rowHeight, height: rowHeight }}
            >
              {tab ? t("timeline.thread") : t("timeline.worker", { n: worker + 1 })}
            </div>
          ))}
          <div aria-hidden="true" className="relative h-5 text-[13px] text-second">
            {marks.map((mark) => (
              <span key={mark} className="absolute top-1 -translate-x-1/2 whitespace-nowrap" style={{ left: x(mark) }}>
                {mark === 0 ? "0 ms" : decimal(mark)}
              </span>
            ))}
          </div>
        </div>
      </div>
      {!tab && measured.threads > workers && (
        <p className="mt-1.5 text-sm text-second">{t("timeline.cut", { n: workers, all: measured.threads })}</p>
      )}
      <figcaption className="sr-only">
        {flows
          .map((flow) =>
            t("timeline.spoken", { name: flow.name, begin: milliseconds(flow.begin), end: milliseconds(flow.end) }),
          )
          .join(" ")}
      </figcaption>
    </figure>
  );
}
