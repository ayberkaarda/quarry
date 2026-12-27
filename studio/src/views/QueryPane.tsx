import { useEffect, useState, type ReactNode } from "react";
import type { EngineError } from "../engine/api.ts";
import { useTexts } from "../i18n/context.tsx";
import type { Key } from "../i18n/index.ts";
import { useStudio, useStudioState } from "../state/context.tsx";
import type { OpenFile, Run, StudioState } from "../state/studio.ts";
import { SqlEditor, type Marked } from "../ui/SqlEditor.tsx";
import { SqlText } from "../ui/SqlText.tsx";

/** The limits that can be chosen for joins, aggregates and sorts. */
export const budgets = [16 * 1024, 64 * 1024, 256 * 1024, 1024 * 1024, 16 * 1024 * 1024];

/** Errors that stay the same as long as the text is the same. */
export const lasting: ReadonlySet<EngineError["code"]> = new Set(["syntax", "unsupported", "binding"]);

/** The text of the query that the plan and the result belong to. */
function textOf(run: Run): string | null {
  if (run.is === "none") return null;
  return run.is === "finished" ? run.finished.text : run.text;
}

export function isStale({ run, text }: StudioState): boolean {
  const shown = textOf(run);
  return shown !== null && shown.trim() !== text.trim();
}

function markedPart({ run, text }: StudioState): Marked | null {
  if (run.is === "failed" && run.text === text && run.error.where) return { ...run.error.where, whole: true };
  if (run.is === "finished" && run.finished.text === text && run.nothing?.where)
    return { ...run.nothing.where, whole: false };
  return null;
}

/** The left side: the query, the button that runs it, and below that a place for what came out. */
export function QueryPane({ place, short }: { place: (element: HTMLElement | null) => void; short: boolean }) {
  const studio = useStudio();
  const state = useStudioState();
  const { t } = useTexts();
  const { run, engine, tables } = state;
  const isRunning = run.is === "running";
  const failed = run.is === "failed" && run.text === state.text && lasting.has(run.error.code);
  const canRun = engine.phase === "ready" && tables !== null && !failed && state.text.trim() !== "";
  const title = state.sample ? t(`sample.${state.sample}` as Key) : t("sample.own");

  return (
    <div className="flex min-h-0 min-w-0 flex-col bg-pane px-6 pt-3 pb-3 max-wide:px-4 wide:overflow-y-auto">
      <div className="flex min-h-[30px] items-center justify-between gap-3">
        <h2 className="text-[22px] leading-[25px]">{t("query.title")}</h2>
        <select
          aria-label={t("query.samples")}
          className="plain min-w-0 max-w-[78%] flex-initial text-right text-sm text-second"
          value={state.sample ?? ""}
          title={title}
          onChange={(event) => {
            studio.choose(event.target.value);
          }}
        >
          {!state.sample && <option value="">{t("sample.own")}</option>}
          {studio.samples.map(({ id }) => (
            <option key={id} value={id}>
              {t(`sample.${id}` as Key)}
            </option>
          ))}
        </select>
      </div>
      <div className={`mt-2 flex-none overflow-auto ${short ? "max-h-[243px] border-b border-rule" : "max-h-[354px]"}`}>
        <SqlEditor
          text={state.text}
          label={t("query.editor")}
          tables={tables ?? []}
          marked={markedPart(state)}
          onChange={studio.edit}
          onRun={() => {
            if (canRun) void studio.run();
          }}
        />
      </div>
      <div className="flex flex-none items-center gap-3.5 pt-3.5 pb-3.5">
        {isRunning ? (
          <button type="button" key="run" className="button button-next min-w-[88px]" onClick={() => void studio.cancel()}>
            {t(engine.phase === "cancelling" ? "run.cancelling" : "run.cancel")}
          </button>
        ) : (
          <button
            type="button"
            key="run"
            className="button button-main min-w-[88px] text-base"
            aria-disabled={!canRun}
            onClick={() => {
              if (canRun) void studio.run();
            }}
          >
            {t("run.run")}
          </button>
        )}
        <kbd className="font-sans text-sm text-second max-wide:hidden">{t("run.key")}</kbd>
        <Status state={state} />
      </div>
      {isStale(state) && !isRunning && (
        <div role="status" className="mb-3 flex-none border-2 border-dashed border-ink px-3 py-2 text-sm leading-5">
          {t("stale.note")}
          <button
            type="button"
            className="block min-h-8 font-bold underline"
            onClick={() => {
              studio.edit(textOf(run) ?? "");
            }}
          >
            {t("stale.restore")}
          </button>
        </div>
      )}
      <div ref={place} className="flex flex-[1_0_auto] flex-col gap-4" />
      <PaneFoot />
    </div>
  );
}

/** One short sentence about the run. */
function Status({ state: { run, engine, tables, info } }: { state: StudioState }) {
  const { t, count, time } = useTexts();
  const place = "mono ml-auto text-right text-[13.5px] leading-[18px]";
  if (run.is === "running") return <Elapsed since={run.since} className={place} />;
  let text: string;
  if (engine.phase === "failed" || engine.phase === "stopped") text = t("status.noEngine");
  else if (!info) text = t("status.waiting");
  else if (!tables) text = t("status.sample");
  else if (run.is === "none") text = t("status.notRun");
  else if (run.is === "failed") {
    const line = run.error.where?.line;
    text = line ? t("status.error", { line }) : t("status.failed");
  } else if (run.is === "cancelled") text = t("status.stopped", { time: time(run.milliseconds) });
  else {
    const { measurement, plan, milliseconds } = run.finished;
    if (plan && !measurement) text = t("status.explained");
    else
      text = measurement
      ? t("status.ran", {
          time: measurement.milliseconds < 100 ? time(measurement.milliseconds) : `${count(measurement.milliseconds)}\u00a0ms`,
          n: measurement.runs,
        })
      : t("status.done", { time: time(milliseconds) });
  }
  return (
    <span role="status" className={place}>
      {text}
    </span>
  );
}

function Elapsed({ since, className }: { since: number; className: string }) {
  const { now } = useStudio();
  const { t, count } = useTexts();
  const [passed, setPassed] = useState(() => now() - since);
  useEffect(() => {
    const timer = setInterval(() => {
      setPassed(now() - since);
    }, 100);
    return () => {
      clearInterval(timer);
    };
  }, [now, since]);
  return (
    <span role="timer" className={className}>
      {t("status.running", { time: `${count(passed)} ms` })}
    </span>
  );
}

function PaneFoot() {
  const studio = useStudio();
  const { budget, info } = useStudioState();
  const { t, bytes } = useTexts();
  return (
    <div className="mt-3 flex flex-none flex-wrap items-center justify-between gap-x-4 border-t border-rule pt-1.5 text-[13px] text-second">
      <label className="flex items-center gap-1">
        {t("budget.label")}
        <select
          className="plain"
          value={budget ?? 0}
          onChange={(event) => {
            studio.setBudget(Number(event.target.value) || null);
          }}
        >
          <option value={0}>{t("budget.none")}</option>
          {[...new Set([...budgets, ...(budget ? [budget] : [])])]
            .sort((a, b) => a - b)
            .map((value) => (
              <option key={value} value={value}>
                {bytes(value)}
              </option>
            ))}
        </select>
      </label>
      <span className="flex items-center gap-3">
        {info && <span>Quarry {info.version}</span>}
        <a href="./licences.txt" className="py-1">
          {t("foot.licences")}
        </a>
      </span>
    </div>
  );
}

/** The left side while a plan from a file is open. Its query cannot run here, because its tables may be elsewhere. */
export function FilePane({ file, children }: { file: OpenFile; children: ReactNode }) {
  const studio = useStudio();
  const { t } = useTexts();
  const { measured } = file.document;
  return (
    <div className="flex min-h-0 min-w-0 flex-col bg-pane px-6 pt-3 pb-3 max-wide:px-4 wide:overflow-y-auto">
      <div className="mb-2 flex min-h-[30px] items-center justify-between gap-3">
        <h2 className="text-[22px] leading-[25px]">{t("query.title")}</h2>
        <span className="truncate text-sm text-second">
          {measured ? t("file.native", { n: measured.threads, name: file.name }) : t("file.planned", { name: file.name })}
        </span>
      </div>
      <SqlText text={file.document.query} label={t("query.title")} />
      <div className="py-3.5">
        <button type="button" className="button button-small" onClick={studio.closeFile}>
          {t("file.close")}
        </button>
      </div>
      <div className="flex min-h-0 flex-1 flex-col gap-4">{children}</div>
    </div>
  );
}
