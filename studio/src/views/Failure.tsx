import type { CSSProperties } from "react";
import type { EngineError } from "../engine/api.ts";
import { useTexts } from "../i18n/context.tsx";
import { kindOf, translateMessage, type Message } from "../i18n/messages.ts";
import type { Place } from "../plan/types.ts";
import { useStudio, useStudioState } from "../state/context.tsx";
import { placeNow, type Done } from "../state/studio.ts";
import { Facts, Section } from "../ui/parts.tsx";
import { examples } from "./examples.ts";
import { Split } from "./Studio.tsx";

const page = "px-12 pt-8 pb-8 max-wide:px-4 max-wide:pt-6";

export function Words({ message }: { message: Message }) {
  return <span lang={message.language}>{message.text}</span>;
}

/** The part of the query that an error means, with the line around it. */
export function ErrorPlace({ text, where, large = false }: { text: string; where: Place; large?: boolean }) {
  const from = text.lastIndexOf("\n", Math.max(0, where.begin - 1)) + 1;
  const to = text.indexOf("\n", where.begin);
  const line = text.slice(from, to < 0 ? undefined : to);
  const begin = where.begin - from;
  const end = Math.min(line.length, Math.max(begin + 1, where.end - from));
  return (
    <div
      role="region"
      tabIndex={0}
      aria-label={line}
      className={`mono flex overflow-x-auto bg-pane whitespace-pre ${large ? "px-5 py-[18px] text-lg leading-8" : "px-3 py-2.5 text-[13.5px] leading-6"}`}
    >
      <span className="mr-5 flex-none text-second">{where.line}</span>
      <span>
        {line.slice(0, begin)}
        <mark className="border-b-3 border-ink bg-vermilion py-0.5 font-semibold text-ink">
          {line.slice(begin, end) || " "}
        </mark>
        {line.slice(end)}
      </span>
    </div>
  );
}

/** What the statements before the one that failed or was cancelled have done. */
export function DoneBefore({ done }: { done: Done }) {
  const texts = useTexts();
  if (done.statements === 0) return null;
  return (
    <div className="mt-2 text-pretty">
      <p>{texts.t("done.before", { n: done.statements })}</p>
      <ul className="mt-1 text-sm">
        {done.messages.map((message, index) => (
          <li key={index}>
            <Words message={translateMessage(message, texts)} />
          </li>
        ))}
      </ul>
    </div>
  );
}

/** What went wrong, where, and the way out. */
export function Failure({ error, text }: { error: EngineError; text: string }) {
  const studio = useStudio();
  const { text: now } = useStudioState();
  const texts = useTexts();
  const { t } = texts;
  const message = translateMessage(error.message, texts);
  const hint = error.hint ? translateMessage(error.hint, texts) : null;
  const { where, replacement } = error;
  const column = where ? where.begin - text.lastIndexOf("\n", Math.max(0, where.begin - 1)) : 0;
  return (
    <div role="alert" className={page}>
      <div className="max-w-[820px]">
        <p className="text-sm font-semibold">{t(kindOf(error))}</p>
        <h1 className="mt-1 mb-7 break-words">
          <Words message={message} />
        </h1>
        {where && (
          <>
            <ErrorPlace text={text} where={where} large />
            <p className="mt-2.5">{t("failure.place", { line: where.line, column })}</p>
          </>
        )}
        {(hint ?? replacement) && (
          <section className="mt-8 border-t-2 border-ink pt-4">
            <h2 className="mb-1.5 break-words">
              {replacement ? t("failure.closest", { name: replacement }) : t("failure.wayOut")}
            </h2>
            {hint && !replacement && (
              <p>
                <Words message={hint} />
                {/[.?!]$/.test(hint.text) ? "" : "."}
              </p>
            )}
            {replacement && where && placeNow(text, now, where) && (
              <button
                type="button"
                className="button button-next mt-2.5"
                onClick={() => void studio.replace(text, where, replacement)}
              >
                {t("failure.use", { name: replacement })}
              </button>
            )}
          </section>
        )}
        <p className="mt-8 text-sm">
          <a href="#/errors" className="inline-block py-1">
            {t("failure.all")}
          </a>
        </p>
      </div>
    </div>
  );
}

/** The memory limit was too small, drawn as what has to fit into it. */
export function MemoryFailure({ error }: { error: EngineError }) {
  const studio = useStudio();
  const { t, bytes } = useTexts();
  const { memory } = error;
  if (!memory) return null;
  const { limitBytes, neededBytes, availableBytes } = memory;
  const others = Math.max(0, limitBytes - availableBytes);
  const all = others + neededBytes;
  // Without files a step stops where its memory ends. Nobody knows then how much would have been enough.
  const open = neededBytes <= availableBytes + 1;
  const step = t(stepNames[memory.step] ?? "memory.step");
  const enough = Number(/ (\d+(?:\.\d+)?) (KB|MB) are enough/.exec(error.hint ?? "")?.[1] ?? 0);
  const unit = / MB are enough/.test(error.hint ?? "") ? 1024 * 1024 : 1024;
  const least = enough > 0 ? enough * unit : null;
  const spill = examples.find((example) => example.id === "spill");
  return (
    <Split
      left={
        <Section title={t("file.run")}>
          <Facts
            facts={[
              [t("file.budget"), bytes(limitBytes)],
              [t("memory.needed"), open ? t("memory.over", { bytes: bytes(all) }) : bytes(all), true],
              [t("memory.stopped"), step],
              [t("result.title"), t("memory.none")],
            ]}
          />
        </Section>
      }
      right={
        <div role="alert" className="px-8 pt-6 pb-8 max-wide:px-4">
          <h1>
            {open
              ? t("memory.titleOpen", { step, left: bytes(availableBytes) })
              : t("memory.title", { step, needed: bytes(neededBytes), left: bytes(availableBytes) })}
          </h1>
          <p className="mt-2.5 max-w-[820px] text-base leading-[23px] text-pretty">{t("memory.text")}</p>
          <section className="mt-7 max-w-[932px] border-t-2 border-ink pt-3">
            <h2>{t("memory.together")}</h2>
            <MemoryBar
              limit={limitBytes}
              open={open}
              parts={[
                ...(others > 0 ? [{ name: t("memory.others"), bytes: others, colour: "#111" }] : []),
                { name: step, bytes: neededBytes, colour: "#a3a39d" },
              ]}
            />
          </section>
          <section className="mt-9 max-w-[820px] border-t-2 border-ink pt-3">
            <h2>{t("memory.ways")}</h2>
            <ol className="mt-1.5 list-decimal pl-5.5 text-base leading-[26px]">
              <li>{least ? t("memory.more", { bytes: bytes(least) }) : t("memory.moreUnknown")}</li>
              <li>{t("memory.native")}</li>
            </ol>
            <div className="mt-6 flex flex-wrap gap-3">
              <button
                type="button"
                className="button button-next"
                onClick={() => {
                  studio.setBudget(null);
                  void studio.run();
                }}
              >
                {t("memory.run")}
              </button>
              {spill && (
                <button type="button" className="button" onClick={() => void studio.openExample(spill)}>
                  {t("memory.spill")}
                </button>
              )}
            </div>
          </section>
        </div>
      }
    />
  );
}

const stepNames = {
  JOIN: "memory.join",
  "GROUP BY": "memory.group",
  "ORDER BY": "memory.sort",
  DISTINCT: "memory.distinct",
} as Record<string, "memory.join" | "memory.group" | "memory.sort" | "memory.distinct" | undefined>;

export interface MemoryPart {
  name: string;
  bytes: number;
  colour: string;
}

/** Parts of the memory in one row, and the limit as a line through it. An open row goes on for nobody knows how long. */
export function MemoryBar({ limit, parts, open = false }: { limit: number; parts: MemoryPart[]; open?: boolean }) {
  const { t, bytes } = useTexts();
  const all = parts.reduce((sum, part) => sum + part.bytes, 0);
  const whole = Math.max(all, limit) * (open ? 1.5 : 1.06);
  const at = (limit / whole) * 100;
  const name = t("memory.budget", { bytes: bytes(limit) });
  return (
    <div className="relative mt-3 pt-8">
      <div className="flex">
        {parts.map((part) => (
          <div key={part.name} className="min-w-[72px] pr-0.5 max-wide:min-w-14" style={{ width: `${(part.bytes / whole) * 100}%` }}>
            <div className="h-10" style={{ background: part.colour }} />
            <div className="mt-1.5 text-[13px] leading-[17px]">{part.name}</div>
            <div className="mono text-[13px] leading-[17px]">{bytes(part.bytes)}</div>
          </div>
        ))}
        {open && (
          <div className="relative flex-1">
            <LimitLine style={{ left: -2 }} name={name} left />
            <div className="h-10 border-2 border-l-0 border-dashed border-ink" />
            <div className="mt-1.5 pl-3 text-[13px] leading-[17px]">{t("memory.unknown")}</div>
          </div>
        )}
      </div>
      {!open && <LimitLine style={{ left: `${at}%`, top: 0 }} name={name} left={at > 60} />}
    </div>
  );
}

function LimitLine({ name, left, style }: { name: string; left: boolean; style: CSSProperties }) {
  return (
    <div className="absolute -top-8 h-[78px] w-[5px] border border-ink bg-vermilion" style={style}>
      <div className={`absolute -top-px text-sm font-semibold whitespace-nowrap ${left ? "right-3" : "left-3"}`}>{name}</div>
    </div>
  );
}

/** The first visit: what is still on its way. */
export function Loading() {
  const studio = useStudio();
  const { engine, info, problem } = useStudioState();
  const texts = useTexts();
  const { t, bytes, wholePercent } = texts;
  const starting = engine.phase === "starting" ? engine : null;
  const total = starting?.totalBytes ?? null;
  const share = info ? 1 : starting && total ? Math.min(1, starting.loadedBytes / total) : 0;
  return (
    <div className={page}>
      <h1>{t("loading.title")}</h1>
      <p className="mt-2.5 max-w-[640px] text-base leading-[23px] text-pretty">{t("loading.text")}</p>
      <div className="mt-10 max-w-[820px]">
        <Load
          name={t("loading.engine")}
          detail={
            info
              ? t("loading.version", { version: info.version })
              : total
                ? t("loading.bytes", { loaded: bytes(starting?.loadedBytes ?? 0), total: bytes(total) })
                : bytes(starting?.loadedBytes ?? 0)
          }
          state={info ? t("loading.done") : share >= 1 ? t("loading.starting") : t("loading.share", { share: wholePercent(share) })}
          share={share}
        />
        <Load
          name={t("loading.sample")}
          detail={t("loading.tables")}
          state={problem ? t("loading.failed") : t(info ? "loading.making" : "loading.waiting")}
          share={null}
        />
      </div>
      {problem && (
        <div role="alert" className="mt-6 max-w-[820px]">
          <p>
            <Words message={translateMessage(problem.message, texts)} />
          </p>
          <button type="button" className="button button-next mt-3" onClick={() => void studio.openSample()}>
            {t("loading.again")}
          </button>
        </div>
      )}
    </div>
  );
}

function Load({ name, detail, state, share }: { name: string; detail: string; state: string; share: number | null }) {
  return (
    <section aria-label={name} className="mb-7 border-t-2 border-ink pt-4">
      <div className="mb-3 flex items-baseline gap-3.5">
        <h2>{name}</h2>
        <span className="mono text-sm">{detail}</span>
        <span role="status" className="ml-auto text-right text-sm font-semibold">
          {state}
        </span>
      </div>
      {share === null ? (
        <div className="border-t-2 border-dashed border-thin" />
      ) : (
        <div
          role="progressbar"
          aria-label={name}
          aria-valuenow={Math.round(share * 100)}
          aria-valuemin={0}
          aria-valuemax={100}
          className="h-[26px] border border-ink"
        >
          <div className="h-full origin-left bg-ink" style={{ transform: `scaleX(${share})` }} />
        </div>
      )}
    </section>
  );
}

/** The engine could not be loaded, or it is gone. */
export function NotReady() {
  const studio = useStudio();
  const { engine } = useStudioState();
  const texts = useTexts();
  const { t, list } = texts;
  const stopped = engine.phase === "stopped" ? engine.notice : null;
  const failed = engine.phase === "failed" ? engine.error : null;
  const lost = stopped?.lostTables.filter((table) => table.origin !== "sample").map((table) => table.name) ?? [];
  return (
    <div role="alert" className={page}>
      <div className="max-w-[820px]">
        <h1>{t(stopped ? (stopped.reason === "cancel" ? "ended.cancel" : "ended.crash") : "ended.failed")}</h1>
        <p className="mt-2.5 text-base leading-[23px] text-pretty">
          {t(stopped ? "ended.text" : "ended.failedText")} {lost.length > 0 && t("ended.lost", { tables: list(lost) })}
        </p>
        {(failed ?? stopped) && (
          <p lang="en" className="mono mt-4 bg-pane px-5 py-3 text-[13.5px] break-words">
            {failed?.message ?? stopped?.detail}
          </p>
        )}
        <button type="button" className="button button-next mt-6" onClick={() => void studio.restart()}>
          {t("ended.restart")}
        </button>
      </div>
    </div>
  );
}
