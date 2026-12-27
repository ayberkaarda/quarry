import { createContext, use, useMemo, useRef, useState, type ReactNode } from "react";
import { createPortal } from "react-dom";
import { useTexts } from "../i18n/context.tsx";
import { translateMessage } from "../i18n/messages.ts";
import type { ViewportHandle } from "../plan/Viewport.tsx";
import { isSimple } from "../plan/layout.ts";
import { below, createModel, nameOfPart, type Block, type Model } from "../plan/model.ts";
import { partName } from "../plan/PlanCanvas.tsx";
import type { Place, PlanDocument } from "../plan/types.ts";
import { explain, groupsOf, headline, lead, subtitle, title, type Group } from "../plan/words.ts";
import { useStudio, useStudioState } from "../state/context.tsx";
import { mostValues, placeNow, type Finished, type OpenFile, type Run } from "../state/studio.ts";
import { ProgressMark } from "../ui/marks.tsx";
import { Facts, Section } from "../ui/parts.tsx";
import { useSize } from "../ui/useSize.ts";
import { useWide } from "../ui/useMedia.ts";
import { DoneBefore, Failure, Loading, MemoryFailure, NotReady, Words } from "./Failure.tsx";
import { isRoomy, LargePlan, RoomyPlan, useLevel } from "./PlanArea.tsx";
import { FilePane, isStale, lasting, QueryPane } from "./QueryPane.tsx";
import { ResultTable } from "./ResultTable.tsx";
import { Spill, spilledBlock, writtenBytes } from "./Spill.tsx";
import { Tables } from "./Tables.tsx";

interface Places {
  left: HTMLElement | null;
  right: HTMLElement | null;
}
const PlacesContext = createContext<Places>({ left: null, right: null });

/** The main screen: the query on the left, its plan on the right. */
export function StudioView() {
  const { file, run } = useStudioState();
  const [left, setLeft] = useState<HTMLElement | null>(null);
  const [right, setRight] = useState<HTMLElement | null>(null);
  const places = useMemo(() => ({ left, right }), [left, right]);
  const plan =
    run.is === "finished" ? run.finished.plan : run.is === "none" || run.is === "failed" ? null : run.plan;
  const short = useMemo(() => plan !== null && !isSimple(createModel(plan)), [plan]);
  if (file) return <FileView key={file.name} />;
  // The editor stays the same one in every state, or it would lose the focus with each run.
  return (
    <main className="grid min-h-0 flex-1 wide:grid-cols-[clamp(400px,30.84vw,560px)_minmax(0,1fr)]">
      <QueryPane short={short} place={setLeft} />
      <div ref={setRight} className="min-h-0 min-w-0 wide:overflow-auto" />
      <PlacesContext value={places}>
        <Content />
      </PlacesContext>
    </main>
  );
}

function Content() {
  const { run, engine, tables } = useStudioState();
  if (engine.phase === "failed" || engine.phase === "stopped") return <Split left={<Quiet />} right={<NotReady />} />;
  if (!tables) return <Split left={<Quiet />} right={<Loading />} />;
  switch (run.is) {
    case "none":
      return <Split left={<Quiet />} right={<Tables tables={tables} />} />;
    case "failed":
      return run.error.memory ? (
        <MemoryFailure error={run.error} />
      ) : (
        <Split left={<Quiet />} right={<Failure error={run.error} text={run.text} />} />
      );
    case "running":
    case "cancelled":
      return <Unfinished run={run} />;
    case "finished":
      return run.finished.plan ? (
        <Finish key={run.finished.text} finished={run.finished} plan={run.finished.plan} run={run} />
      ) : (
        <Split left={<Messages finished={run.finished} />} right={<Tables tables={tables} done />} />
      );
  }
}

/** What a state shows below the query and next to it. */
export function Split({ left, right }: { left: ReactNode; right: ReactNode }) {
  const places = use(PlacesContext);
  return (
    <>
      {places.left && createPortal(left, places.left)}
      {places.right && createPortal(right, places.right)}
    </>
  );
}

/** The left side below the query while there is no result. */
function Quiet() {
  const { run, info } = useStudioState();
  const { t } = useTexts();
  const failed = run.is === "failed" ? run : null;
  // These are found before the query begins. All other errors end it on the way.
  const notStarted = failed && lasting.has(failed.error.code);
  const text = failed ? (notStarted ? "result.notStarted" : "result.stopped") : info ? "result.none" : "result.nothing";
  return (
    <Section title={t("result.title")}>
      <p>{t(text)}</p>
      {failed && <DoneBefore done={failed.done} />}
    </Section>
  );
}

function Messages({ finished }: { finished: Finished }) {
  const texts = useTexts();
  const { t } = texts;
  return (
    <Section title={t("result.title")}>
      {finished.messages.map((message, index) => (
        <p key={index}>
          <Words message={translateMessage(message, texts)} />
        </p>
      ))}
    </Section>
  );
}

/** Which step somebody looks at. It is the one of the headline until another one is chosen. */
function useSelection(model: Model) {
  const texts = useTexts();
  const [chosen, choose] = useState<number | null>(null);
  const first = useMemo(() => lead(model, texts), [model, texts]);
  const block = (chosen === null ? null : model.byStep.get(chosen)) ?? first;
  return { block, choose: (next: Block) => { choose(next.id); } };
}

/** A query that has run: the plan with the slowest step, and the rows. */
function Finish({ finished, plan, run }: { finished: Finished; plan: PlanDocument; run: Extract<Run, { is: "finished" }> }) {
  const state = useStudioState();
  const model = useMemo(() => createModel(plan), [plan]);
  const { block, choose } = useSelection(model);
  const viewport = useRef<ViewportHandle>(null);
  const zoom = useLevel();
  const stale = isStale(state);
  const { nothing } = run;
  const simple = isSimple(model);
  const go = (part: Block) => {
    zoom.setLevel(2);
    zoom.setFolded(new Set([...zoom.folded].filter((id) => id !== part.id)));
    // The place of the part is only known after the new level is drawn.
    requestAnimationFrame(() => requestAnimationFrame(() => viewport.current?.show(part)));
  };
  return (
    <Split
      left={
        <>
          {!simple && <TimeByStep model={model} selected={block} onSelect={choose} />}
          {!simple && <Parts model={model} onGo={go} />}
          <Result finished={finished} model={model} />
        </>
      }
      right={
        <Plan model={model} selected={block} onSelect={choose} zoom={zoom} viewport={viewport} stale={stale}>
          {nothing ? <NoRows run={run} /> : null}
        </Plan>
      }
    />
  );
}

interface PlanProps {
  model: Model;
  /** Nothing is selected as long as there is nothing to say about a step. */
  selected: Block | null;
  onSelect: (block: Block) => void;
  zoom: ReturnType<typeof useLevel>;
  viewport?: React.Ref<ViewportHandle>;
  stale?: boolean;
  /** Takes the place of the headline. */
  children?: ReactNode;
}

/** The right side: a headline, the selected step, and the plan. */
export function Plan({ model, selected, onSelect, zoom, viewport, stale = false, children }: PlanProps) {
  const texts = useTexts();
  const { t } = texts;
  const wide = useWide();
  const [frame, size] = useSize<HTMLDivElement>();
  const name = selected && title(selected, texts);
  const framed = useMemo(
    () => new Set(groupsOf(model, texts).find((group) => group.name === name)?.blocks.map((block) => block.id)),
    [model, texts, name],
  );
  const roomy = size !== null && isRoomy(model, size.width);
  const old = stale && (
    <div className="inline-block border-2 border-dashed border-ink bg-white px-3 py-1.5 text-sm font-semibold">
      {t("stale.plan")}
    </div>
  );
  return (
    <div ref={frame} className="flex h-full min-h-0 flex-col">
      {size &&
        (roomy ? (
          <>
            {children}
            <div className="min-h-0 flex-1">
              <RoomyPlan model={model} selected={selected?.id ?? null} onSelect={onSelect} clear={children ? 0 : 464}>
                {stale && <div className="absolute top-5 left-6">{old}</div>}
                {!children && (
                  <div className="absolute top-6 right-6" style={{ width: Math.min(478, size.width * 0.48) }}>
                    <h1>{headline(model, texts)}</h1>
                    {/* The button stands above the names of the tables, where no edge runs. */}
                    {selected && <Selected block={selected} model={model} aside="pl-[30.5%]" />}
                  </div>
                )}
              </RoomyPlan>
            </div>
          </>
        ) : (
          <>
            {children}
            <LargePlan
              model={model}
              selected={selected?.id ?? null}
              onSelect={onSelect}
              framed={framed}
              level={zoom.level}
              onLevel={zoom.setLevel}
              folded={zoom.folded}
              onFolded={zoom.setFolded}
              flowing={!wide || Boolean(children)}
              {...(viewport && { viewport })}
              title={
                (stale || !children) && (
                  <>
                    {old}
                    {!children && <h1 className="text-[30px] leading-8 font-bold">{headline(model, texts)}</h1>}
                  </>
                )
              }
            />
            {selected && (isSimple(model) || !wide) && (
              <div className="px-6 pb-6 max-wide:px-4">
                <Selected block={selected} model={model} />
              </div>
            )}
          </>
        ))}
    </div>
  );
}

/** Everything about one step in words and numbers. */
function Selected({ block, model, aside = "" }: { block: Block; model: Model; aside?: string }) {
  const texts = useTexts();
  const { t, time, percent, count, bytes } = texts;
  const studio = useStudio();
  const { file } = useStudioState();
  const actual = block.core.actual;
  const read = actual?.file;
  const memory = actual?.memory;
  // The orders are compared by their times, and a query that has not run has none.
  const hasOrders = model.ran && model.document.decisions.joins.some((joins) => joins.orders.length > 1);
  const spilled = memory ? memory.spilledPartitions : 0;
  const facts: [string, string][] = [
    [t("detail.rowsIn"), block.read === null ? "" : count(block.read)],
    [t("detail.chunks"), count(block.steps[0]?.actual?.chunks ?? 0)],
    read
      ? [t("detail.groups"), t("detail.of", { n: read.groupsSkipped, all: read.groupsSkipped + read.groupsRead })]
      : [t("detail.memory"), memory ? bytes(memory.peakBytes) : t("detail.nothing")],
    [t("detail.spilled"), memory && memory.spilledBytes > 0 ? bytes(memory.spilledBytes) : t("detail.nothing")],
  ];
  return (
    <section aria-label={t("detail.label")} aria-live="polite" className="mt-2.5 border-t-2 border-ink pt-2">
      <div className="flex items-baseline gap-3">
        <h2 className="min-w-0 truncate">{title(block, texts)}</h2>
        {model.ran && (
          <span className="mono ml-auto flex-none text-sm">
            {t("detail.share", {
              time: time(block.milliseconds),
              share: percent(block.milliseconds / Math.max(1e-9, model.milliseconds)),
            })}
          </span>
        )}
      </div>
      <p className="truncate text-sm leading-5 text-second" title={subtitle(block, texts)}>
        {subtitle(block, texts)}
      </p>
      <p className="mt-1.5 line-clamp-4 min-h-[63px] text-pretty">{explain(block, texts)}</p>
      {model.ran && (
        <dl className="mt-2.5 grid grid-cols-4 gap-2 text-[13px] leading-[18px] text-second max-wide:grid-cols-2">
          {facts.map(([name, value]) => (
            <div key={name}>
              <dt>{name}</dt>
              <dd className="mono text-sm text-ink">{value}</dd>
            </div>
          ))}
        </dl>
      )}
      <div className={`mt-6 flex gap-3 ${aside}`}>
        {file ? (
          spilledBlock(model) && (
            <button
              type="button"
              className="button button-next"
              onClick={() => {
                studio.look("spill");
              }}
            >
              {t(spilled > 0 ? "spill.show" : "spill.showAny")}
            </button>
          )
        ) : (
          <a href={hasOrders ? "#/why" : "#/stages"} className="button button-next">
            {t(hasOrders ? "nav.why" : "nav.stages")}
          </a>
        )}
      </div>
    </section>
  );
}

/** The steps of a large plan by their name, the slowest ones first. */
export function TimeByStep({ model, selected, onSelect }: { model: Model; selected: Block; onSelect: (block: Block) => void }) {
  const texts = useTexts();
  const { t, milliseconds } = texts;
  const groups = groupsOf(model, texts);
  const shown = groups.slice(0, 5);
  const rest = groups.slice(5);
  const name = title(selected, texts);
  const most = Math.max(shown[0]?.milliseconds ?? 0, 1e-9);
  const parts = model.blocks.find((block) => block.kind === "union")?.sides.length ?? 0;
  const group = groups.find((one) => one.name === name);
  return (
    <Section title={t("steps.title")} aside={parts > 1 ? t("steps.parts", { n: parts }) : undefined}>
      <div>
        {shown.map((one) => (
          <button
            key={one.name}
            type="button"
            aria-pressed={one.name === name}
            onClick={() => {
              const [first] = one.blocks;
              if (first) onSelect(first);
            }}
            className="flex h-[34px] w-full items-center gap-3 border-b border-rule px-2 text-left text-sm hover:bg-selected aria-pressed:bg-white aria-pressed:font-semibold aria-pressed:outline-2 aria-pressed:-outline-offset-2 aria-pressed:outline-ink"
          >
            <span className="w-[124px] flex-none truncate" title={one.name}>
              {one.name}
            </span>
            <span className="flex-1">
              <span aria-hidden="true" className="block h-2.5 bg-ink" style={{ width: `${(one.milliseconds / most) * 100}%` }} />
            </span>
            <span className="mono w-[62px] text-right">{milliseconds(one.milliseconds)}</span>
          </button>
        ))}
        {rest.length > 0 && (
          <div className="flex h-[30px] items-center justify-between px-2 text-sm text-second">
            <span>{t("steps.rest", { n: rest.reduce((all, one) => all + one.blocks.length, 0) })}</span>
            <span className="mono">{milliseconds(rest.reduce((all, one) => all + one.milliseconds, 0))}</span>
          </div>
        )}
      </div>
      {group && <p className="px-2 pt-0.5 text-sm leading-5">{describe(group, texts)}</p>}
    </Section>
  );
}

function describe(group: Group, texts: ReturnType<typeof useTexts>): string {
  const { t, count } = texts;
  const [first] = group.blocks;
  if (!first) return "";
  if (group.blocks.length === 1) return `${subtitle(first, texts)}. ${explain(first, texts)}`;
  const range = (values: number[]) => {
    const [least, most] = [Math.min(...values), Math.max(...values)];
    return least === most ? count(least) : t("steps.range", { least, most });
  };
  return t("steps.each", {
    name: group.name,
    expected: range(group.blocks.map((block) => block.expected)),
    came: range(group.blocks.map((block) => block.came ?? 0)),
  });
}

/** Buttons that go to one part of a UNION ALL. */
function Parts({ model, onGo }: { model: Model; onGo: (part: Block) => void }) {
  const texts = useTexts();
  const { t, milliseconds } = texts;
  const parts = model.blocks.find((block) => block.kind === "union")?.sides ?? [];
  if (parts.length < 2) return null;
  const named = parts.some((part) => nameOfPart(part));
  return (
    <Section title={t(named ? "parts.title" : "parts.titleNumbers")} aside={t("parts.hint")}>
      <div className="grid grid-cols-[repeat(auto-fit,minmax(66px,1fr))] gap-1.5">
        {parts.map((part, index) => (
          <button
            key={part.id}
            type="button"
            className="min-h-12 min-w-0 border border-ink bg-white px-1 text-sm leading-[18px] font-semibold hover:bg-selected"
            onClick={() => {
              onGo(part);
            }}
          >
            <span className="block truncate">{partName(part, index, texts)}</span>
            <span className="mono text-[13px] font-normal">
              {milliseconds(below(part).reduce((all, block) => all + block.milliseconds, 0))}
            </span>
          </button>
        ))}
      </div>
    </Section>
  );
}

function Result({ finished, model }: { finished: Finished; model: Model }) {
  const texts = useTexts();
  const { t } = texts;
  const { result, rows, messages, explained } = finished;
  if (!result || !rows) return <Messages finished={finished} />;
  const { root } = model;
  // A list of the best ones says how many there were to choose from.
  const all = root.kind === "top" && !explained ? root.read : null;
  const grouped = root.spine?.kind === "aggregate" || root.spine?.kind === "distinct";
  const aside =
    all !== null && all > result.rowCount
      ? t(grouped ? "result.groups" : "result.of", { n: result.rowCount, all })
      : t(explained ? "result.lines" : "result.rows", { n: result.rowCount });
  return (
    <section aria-label={t("result.title")} className="flex flex-col border-t-2 wide:min-h-0 wide:flex-[1_0_190px] border-ink pt-2">
      <div className="flex items-baseline justify-between gap-3">
        <h2 className="text-[22px] leading-[25px]">{t("result.title")}</h2>
        {result.rowCount > 0 && <span className="text-sm text-second">{aside}</span>}
      </div>
      {messages.map((message, index) => (
        <p key={index} className="text-sm">
          <Words message={translateMessage(message, texts)} />
        </p>
      ))}
      {result.rowCount === 0 ? (
        <p className="mt-1">
          <b className="font-semibold">{t("result.empty")}</b> {t("result.emptyWhy")}
        </p>
      ) : (
        <ResultTable key={result.id} result={result} rows={rows} code={explained} />
      )}
    </section>
  );
}

/** A condition that no row fulfils, and the value that was probably meant. */
function NoRows({ run }: { run: Extract<Run, { is: "finished" }> }) {
  const studio = useStudio();
  const { t, list } = useTexts();
  const { text: now } = useStudioState();
  const { nothing, finished } = run;
  if (!nothing) return null;
  const { table, column, value, where, values, complete, closest, tableRows } = nothing;
  const quoted = (text: string) => `'${text}'`;
  return (
    <div className="flex-none px-12 pt-6 pb-2 max-wide:px-4">
      <h1 className="break-words">{t("nothing.title", { table, column, value: quoted(value) })}</h1>
      <p className="mt-2.5 max-w-[740px] text-base leading-[23px] text-pretty">
        {where ? t("nothing.line", { line: where.line, n: tableRows, table }) : t("nothing.table", { n: tableRows, table })}{" "}
        {values.length === 0
          ? null
          : values.length <= 12
          ? t("nothing.values", { values: list(values.map(quoted)) })
          : complete
            ? t("nothing.many", { n: values.length })
            : t("nothing.more", { n: mostValues })}
      </p>
      {closest && where && placeNow(finished.text, now, where) && (
        <button
          type="button"
          className="button button-next mt-3.5"
          onClick={() => void studio.replace(finished.text, where, replaced(finished.text, where, closest))}
        >
          {t("nothing.use", { value: quoted(closest), line: where.line })}
        </button>
      )}
    </div>
  );
}

/** The condition with another text in its quotes. */
function replaced(text: string, { begin, end }: Place, by: string): string {
  return text.slice(begin, end).replace(/'(?:[^']|'')*'/, () => `'${by.replaceAll("'", "''")}'`);
}

/** A query that still runs, or that somebody has stopped. The engine has no numbers of a part of a run. */
function Unfinished({ run }: { run: Extract<Run, { is: "running" | "cancelled" }> }) {
  const { t, time } = useTexts();
  const { plan } = run;
  const model = useMemo(() => (plan ? createModel(withoutTimes(plan)) : null), [plan]);
  const zoom = useLevel();
  const [chosen, choose] = useState<Block | null>(null);
  const running = run.is === "running";
  const kept = running || run.done.statements === 0 ? "cancelled.text" : "cancelled.textDone";
  const head = (
    <div className="flex-none px-8 pt-6 pb-2 max-wide:px-4">
      <h1>{running ? t("running.title") : t("cancelled.title", { time: time(run.milliseconds) })}</h1>
      <p className="mt-2.5 max-w-[820px] text-base leading-[23px] text-pretty">
        {t(running ? "running.text" : plan ? kept : `${kept}NoPlan`)}
      </p>
      {!running && <DoneBefore done={run.done} />}
      {model && (
        <p className="mt-3 flex items-center gap-2 text-sm">
          <ProgressMark is={running ? "running" : "stopped"} />
          <span>
            <b className="font-semibold">{t(running ? "running.mark" : "cancelled.mark")}</b>,{" "}
            {t("part.steps", { n: model.document.steps.length })}
          </span>
        </p>
      )}
    </div>
  );
  return (
    <Split
      left={
        running ? (
          <Section title={t("result.title")}>
            <p>{t("running.result")}</p>
          </Section>
        ) : (
          <>
            <Section title={t("result.title")}>
              <p>
                <b className="font-semibold">{t("cancelled.none")}</b> {t("cancelled.noneWhy")}
              </p>
            </Section>
            <Section title={t("cancelled.cleaned")}>
              <Facts
                facts={[
                  [t("cancelled.after"), time(run.outcome.milliseconds)],
                  [t("cancelled.memory"), t("cancelled.all")],
                  [t("cancelled.tables"), t(run.done.tablesChanged ? "cancelled.changed" : "cancelled.same")],
                ]}
              />
            </Section>
          </>
        )
      }
      right={
        model ? (
          <Plan model={model} selected={chosen} onSelect={choose} zoom={zoom}>
            {head}
          </Plan>
        ) : (
          head
        )
      }
    />
  );
}

const withoutTimes = (plan: PlanDocument): PlanDocument => ({ ...plan, measured: null });

/** A plan from a file of the command line. */
function FileView() {
  const { file } = useStudioState();
  const model = useMemo(() => (file ? createModel(file.document) : null), [file]);
  return file && model ? <FileContent file={file} model={model} /> : null;
}

function FileContent({ file, model }: { file: OpenFile; model: Model }) {
  const { looking } = useStudioState();
  const studio = useStudio();
  const { t, bytes, time, count } = useTexts();
  const { block, choose } = useSelection(model);
  const zoom = useLevel();
  const { measured } = model.document;
  const spilled = spilledBlock(model);
  const written = writtenBytes(model);
  return (
    <main className="grid min-h-0 flex-1 wide:grid-cols-[clamp(400px,30.84vw,560px)_minmax(0,1fr)]">
      <FilePane file={file}>
        {measured && (
          <Section title={t("file.run")}>
            <Facts
              facts={[
                [t("file.budget"), measured.memoryLimit === null ? t("budget.none") : bytes(measured.memoryLimit)],
                [t("file.time"), time(measured.milliseconds), true],
                [t("file.threads"), count(measured.threads)],
                [t("file.written"), written > 0 ? bytes(written) : t("detail.nothing"), written > 0],
              ]}
            />
          </Section>
        )}
      </FilePane>
      <div className="min-h-0 min-w-0 wide:overflow-auto">
        {spilled && looking === "spill" ? (
          <Spill
            model={model}
            block={spilled}
            onPlan={() => {
              studio.look("plan");
            }}
          />
        ) : (
          <Plan model={model} selected={block} onSelect={choose} zoom={zoom} />
        )}
      </div>
    </main>
  );
}
