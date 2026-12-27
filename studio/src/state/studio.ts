import type {
  Answer,
  CancelOutcome,
  Cell,
  EngineError,
  EngineInfo,
  EngineState,
  ResultInfo,
  RunOptions,
  SampleQuery,
  StudioEngine,
  TableInfo,
} from "../engine/api.ts";
import { withoutExplain } from "../plan/normalise.ts";
import type { Place, PlanDocument } from "../plan/types.ts";
import { createCsv, type CsvFlow } from "./csv.ts";
import { closestTo } from "./closest.ts";
import { ResultRows } from "./rows.ts";

/** A query is run again until there are this many times, or until it has taken this long together. */
const mostRuns = 5;
const longestSeries = 1000;
/** More different values than this are not looked at for the one that was meant. */
export const mostValues = 10_000;

/** What a series of runs of one query gave. The plan is the one of the run in the middle. */
export interface Measurement {
  plan: PlanDocument;
  milliseconds: number;
  runs: number;
}

export interface Finished {
  text: string;
  /** Nothing if no statement was a query. */
  plan: PlanDocument | null;
  /** Nothing if there is no plan, or if it was only explained. */
  measurement: Measurement | null;
  /** Whether the query can run again without changing any table once more. */
  repeatable: boolean;
  /** The rows of `result` are the text of EXPLAIN. */
  explained: boolean;
  result: ResultInfo | null;
  rows: ResultRows | null;
  messages: string[];
  milliseconds: number;
  budget: number | null;
}

/** A condition that let no row pass, and what the column has instead. */
export interface Nothing {
  table: string;
  tableRows: number;
  column: string;
  value: string;
  where: Place | null;
  values: string[];
  /** Whether these are all values of the column. */
  complete: boolean;
  /** The value of all that looks most like the one of the query. */
  closest: string | null;
}

/** What the statements before the one that did not get to its end have done. It stays. */
export interface Done {
  statements: number;
  messages: string[];
  tablesChanged: boolean;
}

export type Run =
  | { is: "none" }
  | { is: "running"; text: string; since: number; plan: PlanDocument | null; before: Finished | null }
  | { is: "finished"; finished: Finished; nothing: Nothing | null }
  | { is: "failed"; text: string; error: EngineError; plan: PlanDocument | null; budget: number | null; done: Done }
  | {
      is: "cancelled";
      text: string;
      plan: PlanDocument | null;
      milliseconds: number;
      outcome: CancelOutcome;
      done: Done;
    };

/** A plan that the command line has written to a file. */
export interface OpenFile {
  name: string;
  document: PlanDocument;
  /** Whether it came with the page. */
  example: boolean;
}

/** Another order of the joins that was measured. */
export interface Forced {
  order: string;
  answer: Answer<Measurement> | null;
}

export interface StudioState {
  text: string;
  sample: string | null;
  engine: EngineState;
  info: EngineInfo | null;
  /** Null until the sample is there. */
  tables: TableInfo[] | null;
  /** Why there are no tables. */
  problem: EngineError | null;
  run: Run;
  budget: number | null;
  forced: Forced[];
  /** The order that is shown next to the chosen one. */
  comparing: string | null;
  file: OpenFile | null;
  fileError: EngineError | null;
  /** What is shown of a file: the plan, or what had no room in memory. */
  looking: "plan" | "spill";
  csv: CsvFlow | null;
}

export interface StudioServices {
  engine: StudioEngine;
  samples: readonly SampleQuery[];
  readPlan: (source: File | string) => Promise<Answer<PlanDocument>>;
  /** The text of a file next to the page, or null if it is not there. */
  loadExample: (file: string) => Promise<string | null>;
  /** The time in milliseconds, for the display while a query runs. */
  now?: () => number;
}

export type Studio = ReturnType<typeof createStudio>;

const noFile: EngineError = { code: "file", message: "", hint: null, where: null, replacement: null, memory: null };

/** All that the page knows, outside of React. Rows of results are not in here. */
export function createStudio({ engine, samples, readPlan, loadExample, now = () => performance.now() }: StudioServices) {
  const [first] = samples;
  let state: StudioState = {
    text: first?.sql ?? "",
    sample: first?.id ?? null,
    engine: engine.getState(),
    info: null,
    tables: null,
    problem: null,
    run: { is: "none" },
    budget: null,
    forced: [],
    comparing: null,
    file: null,
    fileError: null,
    looking: "plan",
    csv: null,
  };
  const listeners = new Set<() => void>();
  function set(change: Partial<StudioState>): void {
    state = { ...state, ...change };
    for (const listener of listeners) listener();
  }

  engine.subscribe(() => {
    const next = engine.getState();
    if (next.phase === "stopped" || next.phase === "failed") {
      set({ engine: next, tables: null, run: { is: "none" }, csv: null, forced: [], comparing: null });
    } else set({ engine: next });
  });

  async function open(info: Promise<Answer<EngineInfo>>): Promise<void> {
    set({ problem: null });
    const started = await info;
    if (!started.ok) return;
    set({ info: started.value });
    const tables = await engine.openSample();
    if (tables.ok) set({ tables: tables.value });
    else set({ problem: tables.error });
  }

  /**
   * Runs a query a few times, because one time says little about a fast query. The number of runs is odd, so that one of
   * them is in the middle.
   */
  async function measure(text: string, options: RunOptions, begun: number, stopped: () => boolean, firstPlan?: PlanDocument) {
    const plans: PlanDocument[] = firstPlan ? [firstPlan] : [];
    const total = (plan: PlanDocument) => plan.measured?.milliseconds ?? 0;
    while (plans.length < mostRuns && !stopped()) {
      const spent = now() - begun;
      if (plans.length % 2 === 1 && spent + (2 * spent) / plans.length > longestSeries) break;
      const answer = await engine.run(text, { ...options, withRows: false, keepOthers: true });
      // Only the times are missing if somebody cancels a repetition.
      if (!answer.ok && plans.length === 0) return answer;
      if (!answer.ok || !answer.value.plan?.measured) break;
      plans.push(withoutExplain(answer.value.plan));
    }
    if (plans.length % 2 === 0) plans.pop();
    plans.sort((a, b) => total(a) - total(b));
    const plan = plans[(plans.length - 1) / 2];
    if (!plan) return null;
    return { ok: true as const, value: { plan, milliseconds: total(plan), runs: plans.length } };
  }

  /** Runs of the same query more than once would create the same table more than once. */
  const canRepeat = (text: string) => /^\s*(?:--[^\n]*\n\s*)*(?:select|with|\()[^;]*;?\s*$/i.test(text);

  let latest = 0;
  /** What came of cancelling the latest run. It also ends all that the run would still ask for. */
  let cancelling: Promise<CancelOutcome> | null = null;
  const cancelled = () => cancelling;

  async function run(): Promise<void> {
    if (state.run.is === "running" || state.engine.phase !== "ready") return;
    const { text, budget } = state;
    const mine = ++latest;
    const current = () => mine === latest && state.run.is === "running";
    const before = state.run.is === "finished" ? state.run.finished : null;
    const since = now();
    cancelling = null;
    set({ run: { is: "running", text, since, plan: null, before }, forced: [], comparing: null, file: null });
    const planned = engine.prepare(text).then((answer) => {
      if (answer.ok && current() && state.run.is === "running") set({ run: { ...state.run, plan: answer.value } });
      return answer.ok ? answer.value : null;
    });
    const answer = await engine.run(text, { memoryLimit: budget });
    const plan = await planned;
    if (!current()) return;
    if (!answer.ok) {
      const { statements, messages, tables } = answer.done;
      const done = { statements, messages, tablesChanged: isOther(state.tables ?? [], tables) };
      if (done.tablesChanged) set({ tables });
      if (answer.error.code !== "cancelled") {
        set({ run: { is: "failed", text, error: answer.error, plan, budget, done } });
        return;
      }
      const outcome: CancelOutcome = (await cancelled()) ?? { kind: "cancelled", milliseconds: 0 };
      set({ run: { is: "cancelled", text, plan, milliseconds: now() - since, outcome, done } });
      return;
    }
    const { value } = answer;
    if (value.tables) set({ tables: value.tables });
    const own = value.plan && withoutExplain(value.plan);
    const repeatable = canRepeat(value.explained ? (own?.query ?? text) : text);
    const isStopped = () => cancelled() !== null || !current();
    const again = own && repeatable && !value.explained ? await measure(text, { memoryLimit: budget }, since, isStopped, own) : null;
    const once = own?.measured ? { plan: own, milliseconds: own.measured.milliseconds, runs: 1 } : null;
    const measurement = again?.ok ? again.value : once;
    const rows = value.result ? new ResultRows(engine, value.result) : null;
    await rows?.begin();
    const finished: Finished = {
      text,
      plan: measurement?.plan ?? own,
      measurement,
      repeatable,
      explained: value.explained,
      result: value.result,
      rows,
      messages: value.messages,
      milliseconds: value.milliseconds,
      budget,
    };
    const nothing =
      value.result?.rowCount === 0 && measurement && !isStopped()
        ? await findNothing(engine, state.tables ?? [], measurement.plan)
        : null;
    if (current()) set({ run: { is: "finished", finished, nothing } });
  }

  async function openFile(source: File | { name: string; text: string; example: true }) {
    const answer = await readPlan(source instanceof File ? source : source.text);
    if (answer.ok) {
      const example = !(source instanceof File);
      const spilled = answer.value.steps.some((step) => (step.actual?.memory?.spilledBytes ?? 0) > 0);
      set({ looking: spilled ? "spill" : "plan", file: { name: source.name, document: withoutExplain(answer.value), example }, fileError: null });
    } else set({ fileError: answer.error });
    return answer.ok;
  }

  return {
    getState: () => state,
    subscribe: (listener: () => void) => {
      listeners.add(listener);
      return () => {
        listeners.delete(listener);
      };
    },
    samples,
    now,

    start: () => open(engine.info()),
    restart: () => open(engine.restart()),
    openSample: () => open(engine.info()),

    edit: (text: string) => {
      if (text !== state.text) set({ text, sample: samples.find((sample) => sample.sql === text)?.id ?? null });
    },
    choose(id: string) {
      const sample = samples.find((one) => one.id === id);
      if (sample) set({ text: sample.sql, sample: sample.id });
    },
    setBudget: (budget: number | null) => {
      set({ budget });
    },
    /** Puts another text in the place of the query `text` that an error or a hint names, and runs that. */
    async replace(text: string, place: Place, by: string) {
      const now = placeNow(text, state.text, place);
      if (!now) return;
      set({ text: state.text.slice(0, now.begin) + by + state.text.slice(now.end), sample: null });
      await run();
    },

    run,
    async cancel() {
      if (state.run.is !== "running" || cancelling) return;
      cancelling = engine.cancel();
      await cancelling;
    },

    /** Runs the query with another order of the joins and shows both. */
    async force(order: string) {
      if (state.run.is !== "finished" || !state.run.finished.repeatable || state.engine.phase !== "ready") return;
      const { finished } = state.run;
      const known = state.forced.find((one) => one.order === order);
      if (known?.answer) {
        set({ comparing: order });
        return;
      }
      const mine = latest;
      set({ comparing: order, forced: [...state.forced.filter((one) => one !== known), { order, answer: null }] });
      const joinOrders = [order];
      const isOver = () => mine !== latest;
      const answer = await measure(finished.text, { joinOrders, memoryLimit: finished.budget }, now(), isOver);
      if (mine !== latest) return;
      set({ forced: state.forced.map((one) => (one.order === order ? { order, answer } : one)) });
    },

    look(looking: StudioState["looking"]) {
      set({ looking });
    },
    /** Opens a plan that came with the page. */
    async openExample(example: { file: string }) {
      const text = await loadExample(example.file);
      if (text === null) set({ fileError: { ...noFile, message: `${example.file} could not be loaded` } });
      else await openFile({ name: example.file, text, example: true });
    },
    openFile,
    failFile(error: EngineError) {
      set({ fileError: error });
    },
    closeFile: () => {
      set({ file: null, fileError: null });
    },

    csv: createCsv(
      engine,
      () => state.csv,
      (csv) => {
        set({ csv });
      },
      (tables) => {
        // Somebody who has made a table wants to ask it something, not to go on with a plan from a file.
        set({ tables, file: null });
      },
    ),
  };
}

/** Where a part of an old text is in the new one, or null if somebody has changed the part itself or both sides of it. */
export function placeNow(before: string, after: string, { begin, end, line }: Place): Place | null {
  const isWord = (sign: string | undefined) => sign !== undefined && /[\p{L}\p{N}_]/u.test(sign);
  const old = before.slice(begin, end);
  const fits = (at: number) =>
    after.slice(at, at + old.length) === old &&
    isWord(after[at - 1]) === isWord(before[begin - 1]) &&
    isWord(after[at + old.length]) === isWord(before[end]);
  const moved = begin + after.length - before.length;
  const at = after.startsWith(before.slice(0, begin)) ? begin : after.endsWith(before.slice(end)) ? moved : -1;
  if (at < 0 || !fits(at)) return null;
  const lines = (text: string) => text.split("\n").length;
  return { begin: at, end: at + old.length, line: line + lines(after.slice(0, at)) - lines(before.slice(0, begin)) };
}

/** Whether statements have changed the tables. */
function isOther(before: readonly TableInfo[], after: readonly TableInfo[]): boolean {
  const written = (tables: readonly TableInfo[]) =>
    JSON.stringify(tables.map(({ name, rows, columns }) => [name, rows, columns.map((one) => [one.name, one.type])]).sort());
  return written(before) !== written(after);
}

/** Looks for a condition such as `region = 'Cost'` that no row of its table fulfils, and asks for the values. */
async function findNothing(engine: StudioEngine, tables: TableInfo[], plan: PlanDocument): Promise<Nothing | null> {
  for (const step of plan.steps) {
    if (step.operation !== "filter" || step.actual?.rows !== 0 || step.actual.ending !== "complete") continue;
    const scan = plan.steps.find((other) => other.parent === step.id)?.table;
    const [, name = "", quoted = ""] = /^filter (?:[^ ]+\.)?(\w+)(?:#\d+)? = '((?:[^']|'')*)'$/.exec(step.text) ?? [];
    if (!scan || !name) continue;
    const table = tables.find((one) => one.name === scan.name);
    const column = table?.columns.find((one) => one.name === name);
    if (!table || !column) continue;
    const quote = (text: string) => `"${text.replaceAll('"', '""')}"`;
    const [from, what] = [quote(table.name), quote(column.name)];
    // One more than what is looked at tells if there are others.
    const query = `SELECT DISTINCT ${what} FROM ${from} WHERE ${what} IS NOT NULL ORDER BY 1 LIMIT ${mostValues + 1}`;
    const answer = await engine.run(query, { keepOthers: true });
    if (!answer.ok || !answer.value.result) return null;
    const { id, rowCount } = answer.value.result;
    const rows = await engine.rows(id, 0, mostValues);
    await engine.freeResult(id);
    if (!rows.ok) return null;
    const values = rows.value.map(([cell]: Cell[]) => cell).filter((cell): cell is string => typeof cell === "string");
    const value = quoted.replaceAll("''", "'");
    const complete = rowCount <= mostValues;
    const [where = null] = step.places;
    return {
      table: table.name,
      tableRows: table.rows,
      column: column.name,
      value,
      where: where && where.begin < where.end ? where : null,
      values,
      complete,
      closest: complete ? closestTo(value, values) : null,
    };
  }
  return null;
}
