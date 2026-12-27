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
import { readScan } from "../plan/model.ts";
import { withoutExplain } from "../plan/normalise.ts";
import type { PlanDocument } from "../plan/types.ts";
import { createCsv, type CsvFlow } from "./csv.ts";
import { closestTo } from "./closest.ts";
import { ResultRows } from "./rows.ts";

/** A query is run again until there are this many times, or until it has taken this long together. */
const mostRuns = 5;
const longestSeries = 1000;

/** What a series of runs of one query gave. The plan is the one of the run in the middle. */
export interface Measurement {
  plan: PlanDocument;
  milliseconds: number;
  runs: number;
}

export interface Finished {
  text: string;
  /** Nothing if no statement was a query. */
  measurement: Measurement | null;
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
  where: { begin: number; end: number; line: number } | null;
  values: string[];
  /** The value that looks most like the one of the query. */
  closest: string | null;
}

export type Run =
  | { is: "none" }
  | { is: "running"; text: string; since: number; plan: PlanDocument | null; before: Finished | null }
  | { is: "finished"; finished: Finished; nothing: Nothing | null }
  | { is: "failed"; text: string; error: EngineError; plan: PlanDocument | null; budget: number | null }
  | { is: "cancelled"; text: string; plan: PlanDocument | null; milliseconds: number; outcome: CancelOutcome };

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

  /** Runs a query a few times, because one time says little about a fast query. */
  async function measure(text: string, options: RunOptions, begun: number, firstPlan?: PlanDocument | null) {
    const plans: PlanDocument[] = firstPlan ? [firstPlan] : [];
    const total = (plan: PlanDocument) => plan.measured?.milliseconds ?? 0;
    while (plans.length < mostRuns) {
      const average = plans.length > 0 ? (now() - begun) / plans.length : 0;
      if (plans.length > 0 && now() - begun + average > longestSeries) break;
      const answer = await engine.run(text, { ...options, withRows: false, keepOthers: true });
      if (!answer.ok) return answer;
      if (!answer.value.plan) break;
      plans.push(answer.value.plan);
    }
    plans.sort((a, b) => total(a) - total(b));
    const plan = plans[Math.floor((plans.length - 1) / 2)];
    if (!plan) return null;
    return { ok: true as const, value: { plan, milliseconds: total(plan), runs: plans.length } };
  }

  /** Runs of the same query more than once would create the same table more than once. */
  const canRepeat = (text: string) => /^\s*(?:--[^\n]*\n\s*)*(?:select|with|\()[^;]*;?\s*$/i.test(text);

  let latest = 0;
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
      if (answer.error.code !== "cancelled") {
        set({ run: { is: "failed", text, error: answer.error, plan, budget } });
        return;
      }
      const outcome: CancelOutcome = (await cancelled()) ?? { kind: "cancelled", milliseconds: 0 };
      set({ run: { is: "cancelled", text, plan, milliseconds: now() - since, outcome } });
      return;
    }
    const { value } = answer;
    if (value.tables) set({ tables: value.tables });
    const measured =
      value.plan && canRepeat(text) ? await measure(text, { memoryLimit: budget }, since, value.plan) : null;
    const once = value.plan
      ? { plan: value.plan, milliseconds: value.plan.measured?.milliseconds ?? value.milliseconds, runs: 1 }
      : null;
    // Only the times are missing if somebody cancels a repetition.
    const measurement = measured?.ok ? measured.value : once;
    const rows = value.result ? new ResultRows(engine, value.result) : null;
    await rows?.begin();
    const finished: Finished = {
      text,
      measurement,
      result: value.result,
      rows,
      messages: value.messages,
      milliseconds: value.milliseconds,
      budget,
    };
    const nothing =
      value.result?.rowCount === 0 && measurement ? await findNothing(engine, state.tables ?? [], measurement.plan) : null;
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
    /** Puts another text in the place that an error or a hint names, and runs that. */
    async replace(text: string, begin: number, end: number, by: string) {
      set({ text: text.slice(0, begin) + by + text.slice(end), sample: null });
      await run();
    },

    run,
    async cancel() {
      if (state.run.is !== "running" && state.engine.phase !== "busy") return;
      cancelling = engine.cancel();
      const outcome = await cancelling;
      // The run may have been in one of its repetitions. Then there is a result already.
      if (outcome.kind !== "cancelled") cancelling = null;
    },

    /** Runs the query with another order of the joins and shows both. */
    async force(order: string) {
      if (state.run.is !== "finished" || state.engine.phase !== "ready") return;
      const { finished } = state.run;
      const known = state.forced.find((one) => one.order === order);
      if (known?.answer) {
        set({ comparing: order });
        return;
      }
      const mine = latest;
      set({ comparing: order, forced: [...state.forced.filter((one) => one !== known), { order, answer: null }] });
      const joinOrders = [order];
      const answer = await measure(finished.text, { joinOrders, memoryLimit: finished.budget }, now());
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

/** Looks for a condition such as `region = 'Cost'` that no row of its table fulfils, and asks for the values. */
async function findNothing(engine: StudioEngine, tables: TableInfo[], plan: PlanDocument): Promise<Nothing | null> {
  for (const step of plan.steps) {
    if (step.operation !== "filter" || step.actual?.rows !== 0) continue;
    const scan = plan.steps.find((other) => other.parent === step.id && other.operation === "scan");
    const [, name = "", quoted = ""] = /^filter (?:[^ ]+\.)?(\w+)(?:#\d+)? = '((?:[^']|'')*)'$/.exec(step.text) ?? [];
    if (!scan || !name) continue;
    const table = tables.find((one) => one.name === readScan(scan.text).table);
    const column = table?.columns.find((one) => one.name === name);
    if (!table || !column) continue;
    const quote = (text: string) => `"${text.replaceAll('"', '""')}"`;
    const query = `SELECT DISTINCT ${quote(column.name)} FROM ${quote(table.name)} ORDER BY 1 LIMIT 200`;
    const answer = await engine.run(query, { keepOthers: true });
    if (!answer.ok || !answer.value.result) return null;
    const { id } = answer.value.result;
    const rows = await engine.rows(id, 0, 200);
    await engine.freeResult(id);
    if (!rows.ok) return null;
    const values = rows.value.map(([cell]: Cell[]) => cell).filter((cell): cell is string => typeof cell === "string");
    const value = quoted.replaceAll("''", "'");
    const [where = null] = step.places;
    return {
      table: table.name,
      tableRows: table.rows,
      column: column.name,
      value,
      where: where && where.begin < where.end ? where : null,
      values,
      closest: closestTo(value, values),
    };
  }
  return null;
}
