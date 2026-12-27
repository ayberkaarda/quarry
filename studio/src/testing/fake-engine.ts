import type {
  Answer,
  BadRow,
  CancelOutcome,
  Cell,
  ColumnInfo,
  CsvCheck,
  CsvDraft,
  EngineError,
  EngineState,
  ResultInfo,
  RunAnswer,
  RunOptions,
  RunResult,
  StudioEngine,
  TableInfo,
} from "../engine/api.ts";
import type { PlanDocument } from "../plan/types.ts";
import forced from "./documents/instruments-forced.json" with { type: "json" };
import main from "./documents/instruments.json" with { type: "json" };
import large from "./documents/large.json" with { type: "json" };
import noRows from "./documents/no-rows.json" with { type: "json" };
import steps from "./documents/steps.json" with { type: "json" };

/**
 * Answers like the engine and computes nothing. The plans were written by the native engine, so they have the shape
 * of real ones. What it answers depends on words in the query.
 */

export const documents = {
  main: main as unknown as PlanDocument,
  forced: forced as unknown as PlanDocument,
  large: large as unknown as PlanDocument,
  noRows: noRows as unknown as PlanDocument,
};
/** Plans with every kind of join and of step, by what they show. */
export const stepDocuments = steps as unknown as Record<keyof typeof steps, PlanDocument>;

const column = (text: string): ColumnInfo => {
  const [name = "", type = ""] = text.split(" ");
  return { name, type };
};
const table = (name: string, rows: number, columns: string, origin: TableInfo["origin"] = "sample"): TableInfo => ({
  name,
  rows,
  columns: columns.split(", ").map(column),
  origin,
});

export const sampleTables: TableInfo[] = [
  table("plays", 4_915_200, "play_id INTEGER, track_id INTEGER, station_id INTEGER, played_on DATE, seconds INTEGER"),
  table("credits", 240_000, "track_id INTEGER, instrument VARCHAR, musician VARCHAR"),
  table("tracks", 60_000, "track_id INTEGER, title VARCHAR, genre VARCHAR, release_year INTEGER"),
  table("stations", 40, "station_id INTEGER, name VARCHAR, region VARCHAR"),
];

export const failure = (code: EngineError["code"], message: string, more: Partial<EngineError> = {}): EngineError => ({
  code,
  message,
  hint: null,
  where: null,
  replacement: null,
  memory: null,
  ...more,
});

const instruments: Cell[][] = [
  ["voice", "36776", "2137.866111111111"],
  ["guitar", "25776", "1498.67"],
  ["bass", "19021", "1104.6975"],
  ["drums", "18034", "1045.3405555555555"],
  ["keyboard", "14492", "841.3880555555555"],
  ["piano", "7632", "444.06388888888887"],
  ["harp", "6851", "397.3147222222222"],
  ["fiddle", "5570", "324.59222222222223"],
];
const instrumentColumns = ["instrument VARCHAR", "plays BIGINT", "hours DOUBLE"].map(column);

export const badRows: BadRow[] = [
  {
    line: 10_415,
    column: "rating",
    expected: "DECIMAL(2,1)",
    value: "n/a",
    reason: "this is no number",
    hint: null,
    record: '9121,57022,2026-10-05,n/a,false,"Not today, thank you"',
  },
  {
    line: 16_426,
    column: "asked_on",
    expected: "DATE",
    value: "2026-10-32",
    reason: "October has 31 days",
    hint: null,
    record: '14378,43336,2026-10-32,3.5,false,"He said ""louder"", so louder"',
  },
  {
    line: 21_739,
    column: null,
    expected: "6 fields",
    value: "4 fields",
    reason: "4 fields found",
    hint: null,
    record: "19006,34046,2026-11-12,3.0",
  },
  {
    line: 26_130,
    column: "track_id",
    expected: "INTEGER",
    value: "12 884",
    reason: "there is a space inside the number",
    hint: null,
    record: '22842,12 884,2026-11-26,4.5,false,"He said ""louder"", so louder"',
  },
];

export interface FakeOptions {
  /** Milliseconds until an answer. */
  latency?: number;
  /** The engine never finishes loading. */
  loading?: boolean;
  /** It cannot be loaded. */
  broken?: boolean;
  /** The milliseconds of the runs, one after the other. */
  times?: number[];
  /** What each query gives instead of the usual plan. */
  plan?: PlanDocument;
}

const good = <T>(value: T): Answer<T> => ({ ok: true, value });
const bad = (error: EngineError): Answer<never> => ({ ok: false, error });

export class FakeEngine implements StudioEngine {
  /** What was asked, for tests. */
  readonly asked: { text: string; options: RunOptions }[] = [];
  readonly freed: number[] = [];
  /** The CSV files that it has forgotten, and the ones that it still has. */
  readonly dropped: number[] = [];
  readonly drafts = new Set<number>();

  #state: EngineState = { phase: "starting", loadedBytes: 0, totalBytes: null };
  readonly #listeners = new Set<() => void>();
  readonly #options: FakeOptions;
  #tables: TableInfo[] = [];
  readonly #results = new Map<number, (row: number) => Cell[]>();
  #nextResult = 1;
  #stop: (() => void) | null = null;
  #rowsInFile = 0;
  #nextDraft = 1;

  constructor(options: FakeOptions = {}) {
    this.#options = options;
    if (options.loading) this.#set({ phase: "starting", loadedBytes: 1_992_294, totalBytes: 2_831_155 });
    else if (options.broken) this.#set({ phase: "failed", error: failure("engine", "quarry.wasm: 404 Not Found") });
    else this.#set({ phase: "ready" });
  }

  #set(state: EngineState): void {
    this.#state = state;
    for (const listener of this.#listeners) listener();
  }
  #wait(): Promise<void> {
    const { latency } = this.#options;
    return latency ? new Promise((done) => setTimeout(done, latency)) : Promise.resolve();
  }
  async #busy<T>(request: "sample" | "csv" | "prepare" | "run", work: () => T | Promise<T>): Promise<T> {
    this.#set({ phase: "busy", request });
    await this.#wait();
    const answer = await work();
    this.#set({ phase: "ready" });
    return answer;
  }

  getState = () => this.#state;
  subscribe = (listener: () => void) => {
    this.#listeners.add(listener);
    return () => {
      this.#listeners.delete(listener);
    };
  };

  info() {
    if (this.#options.loading) return new Promise<never>(() => undefined);
    if (this.#state.phase === "failed") return Promise.resolve(bad(this.#state.error));
    return Promise.resolve(good({ version: "1.0.0", threads: 1, mostMemoryBytes: 2 ** 31 }));
  }
  restart() {
    this.#set({ phase: "ready" });
    this.#tables = [];
    return this.info();
  }
  /** Ends it as if it had crashed. */
  crash() {
    const lostTables = this.#tables;
    this.#set({ phase: "stopped", notice: { reason: "crash", lostTables, detail: "unreachable executed" } });
  }

  openSample() {
    return this.#busy("sample", () => {
      this.#tables = [...sampleTables];
      return good(this.#tables);
    });
  }
  tables() {
    return Promise.resolve(good(this.#tables));
  }
  storage() {
    const size = 1024;
    return Promise.resolve(
      good([
        ["request_id", "INTEGER", "frame of reference", "15 bits per value, counted from 1", 94, 44],
        ["track_id", "INTEGER", "frame of reference", "16 bits per value, counted from 1", 94, 47],
        ["asked_on", "DATE", "run length", "91 runs", 94, 0.7],
        ["rating", "DECIMAL(2,1)", "dictionary", "9 different values, 4 bits each", 47, 12],
        ["answered", "BOOLEAN", "frame of reference", "1 bit per value", 23, 2.9],
        ["message", "VARCHAR", "dictionary", "46 different values, 6 bits each", 654, 19],
      ].map(([name, type, encoding, reason, plain, stored]) => ({
        column: String(name),
        type: String(type),
        encoding: String(encoding),
        reason: String(reason),
        nulls: 0,
        distinct: null,
        plainBytes: Number(plain) * size,
        storedBytes: Number(stored) * size,
      }))),
    );
  }
  dropTable(name: string) {
    this.#tables = this.#tables.filter((one) => one.name !== name);
    return Promise.resolve(good(null));
  }

  // The name of the file decides: "empty" cannot be read, and "bad" has rows that do not fit.
  inspectCsv(file: File): Promise<Answer<CsvDraft>> {
    return this.#busy("csv", () => {
      if (file.name.includes("empty")) return bad(failure("file", "the CSV file is empty"));
      this.#rowsInFile = file.name.includes("bad") ? 24_000 : 23_996;
      const id = this.#nextDraft++;
      this.drafts.add(id);
      return good({
        id,
        fileName: file.name,
        tableName: file.name.replace(/\W.*$/, ""),
        bytes: 1_393_664,
        delimiter: ",",
        header: true,
        columns: [
          "request_id INTEGER",
          "track_id INTEGER",
          "asked_on DATE",
          "rating DECIMAL(2,1)",
          "answered BOOLEAN",
          "message VARCHAR",
        ].map(column),
        preview: [
          ["1", "48691", "2026-09-01", "1.0", "true", "More cello please"],
          ["2", "52154", "2026-09-01", "3.5", "true", "My favourite\nfrom the coast"],
          ["3", "37274", "2026-09-01", "3.0", "true", "Who plays the flute here?"],
          ["4", "1962", "2026-09-01", "1.5", "true", "The harp solo, please"],
          ["5", "25207", "2026-09-01", "2.5", "true", null],
          ["6", "45405", "2026-09-01", "5.0", "true", "<img src=x onerror=alert(1)>"],
        ],
        sampledRecords: 2048,
      });
    });
  }
  async reinspectCsv(draft: number, { delimiter = ",", header = true }: { delimiter?: string; header?: boolean }) {
    const answer = await this.inspectCsv(new File([], "requests.csv"));
    if (answer.ok) this.drafts.delete(answer.value.id);
    return answer.ok ? good({ ...answer.value, id: draft, delimiter, header }) : answer;
  }
  checkCsv(): Promise<Answer<CsvCheck>> {
    const wrong = this.#rowsInFile === 24_000 ? badRows : [];
    return this.#busy("csv", () =>
      good({ goodRows: 23_996, badRows: wrong.length, bad: wrong, lines: 27_472, blankLines: 0 }),
    );
  }
  keepCsv(draft: number, name: string): Promise<Answer<TableInfo>> {
    if (/\s/.test(name)) return Promise.resolve(bad(failure("binding", `${name} is no name for a table`)));
    const made = table(name, 23_996, "request_id INTEGER, track_id INTEGER", "csv");
    this.#tables = [...this.#tables, made];
    this.drafts.delete(draft);
    return Promise.resolve(good(made));
  }
  dropCsv(draft: number) {
    this.dropped.push(draft);
    this.drafts.delete(draft);
    return Promise.resolve(good(null));
  }

  prepare(text: string): Promise<Answer<PlanDocument>> {
    const error = errorOf(text);
    if (error) return Promise.resolve(bad(error));
    const plan = this.#options.plan ?? planOf(text, {});
    return Promise.resolve(good({ ...notRun(plan), query: text }));
  }

  run(text: string, options: RunOptions = {}): Promise<RunAnswer> {
    this.asked.push({ text, options });
    return this.#busy("run", async (): Promise<RunAnswer> => {
      const statements = text.split(";").filter((one) => one.trim() !== "");
      const messages: string[] = [];
      const value: RunResult = { statements: statements.length, messages, result: null, plan: null, explained: false, tables: null, milliseconds: 66 };
      for (const [index, statement] of statements.entries()) {
        let error = errorOf(text) ?? tooSmall(options.memoryLimit);
        if (!error && statement.includes("plays b") && (await new Promise<boolean>((done) => (this.#stop = () => { done(true); }))))
          error = failure("cancelled", "the query was cancelled");
        if (error) return { ok: false, error, done: { statements: index, messages, tables: this.#tables } };
        const made = /^\s*create table (\w+)/i.exec(statement)?.[1];
        if (made) {
          this.#tables = [...this.#tables, table(made, 3, "a INTEGER", "query")];
          messages.push(`table ${made} created with 3 rows`);
          value.tables = this.#tables;
          continue;
        }
        const plan = { ...(this.#options.plan ?? planOf(statement, options)), query: text };
        const [milliseconds] = this.#options.times?.splice(0, 1) ?? [];
        if (plan.measured && milliseconds !== undefined) plan.measured = { ...plan.measured, milliseconds };
        value.explained = /^\s*explain/i.test(statement);
        value.plan = value.explained && !/analyze/i.test(statement) ? notRun(plan) : plan;
        if (options.withRows !== false) value.result = this.#rows(statement);
      }
      return { ok: true, value };
    });
  }

  #rows(text: string): ResultInfo {
    let columns = instrumentColumns;
    let count = instruments.length;
    let row = (index: number): Cell[] => instruments[index] ?? [];
    if (/^\s*explain/i.test(text)) {
      columns = [column("plan VARCHAR")];
      const lines = documents.main.steps.map((step) => " ".repeat(2 * step.depth) + step.text);
      count = lines.length;
      row = (index) => [lines[index] ?? null];
    } else if (text.includes("SELECT DISTINCT")) {
      const regions = ["Border", "Capital", "Coast", "Hills", "Islands", "North", "South", "Valley"];
      columns = [column("region VARCHAR")];
      count = regions.length;
      row = (index) => [regions[index] ?? null];
    } else if (text.includes("Cost")) count = 0;
    else if (text.includes("listeners >= 1000")) {
      columns = ["played_on DATE", "station VARCHAR", "title VARCHAR", "release_year INTEGER", "seconds INTEGER", "listeners INTEGER"].map(column);
      count = 412_318;
      row = (index) => [
        `2026-${String((index % 12) + 1).padStart(2, "0")}-04`,
        "Gullhaven Radio",
        index % 7 === 3 ? null : `Silver Summer ${index}`,
        "2026",
        String(120 + (index % 200)),
        String(1000 + index),
      ];
    } else if (text.includes("UNION ALL")) {
      columns = ["region VARCHAR", ...instrumentColumns.map(({ name, type }) => `${name} ${type}`)].map((one) => typeof one === "string" ? column(one) : one);
      count = 15;
      row = (index) => [["Coast", "North", "Valley", "Border", "Capital"][index % 5] ?? "", ...(instruments[index % 3] ?? [])];
    }
    const id = this.#nextResult++;
    this.#results.set(id, row);
    return { id, columns, rowCount: count };
  }

  cancel(): Promise<CancelOutcome> {
    if (!this.#stop) return Promise.resolve({ kind: "idle", milliseconds: 0 });
    this.#set({ phase: "cancelling" });
    this.#stop();
    this.#stop = null;
    return Promise.resolve({ kind: "cancelled", milliseconds: 4.2 });
  }

  async rows(result: number, begin: number, count: number) {
    await this.#wait();
    const row = this.#results.get(result);
    if (!row) return bad(failure("engine", `there is no result ${result}`));
    return good(Array.from({ length: count }, (_, index) => row(begin + index)));
  }
  freeResult(result: number) {
    this.freed.push(result);
    this.#results.delete(result);
    return Promise.resolve(good(null));
  }
  dispose() {
    this.#listeners.clear();
  }
}

/** The same plan before a run. */
export const notRun = (plan: PlanDocument): PlanDocument => ({
  ...plan,
  measured: null,
  steps: plan.steps.map((step) => ({ ...step, actual: null, qError: null })),
});

function planOf(text: string, options: RunOptions): PlanDocument {
  if (text.includes("UNION ALL")) return documents.large;
  if (text.includes("Cost")) return documents.noRows;
  const order = options.joinOrders?.[0];
  if (!order) return documents.main;
  const { decisions, ...others } = documents.forced;
  return { ...others, decisions };
}

function errorOf(text: string): EngineError | null {
  const begin = text.indexOf("instrment");
  if (begin < 0) return null;
  const line = text.slice(0, begin).split("\n").length;
  const where = { begin, end: begin + "instrment".length, line };
  return failure("binding", "there is no column instrment", {
    where,
    hint: "did you mean instrument?",
    replacement: "instrument",
  });
}

function tooSmall(limitBytes: number | null | undefined): EngineError | null {
  if (!limitBytes || limitBytes >= 256 * 1024) return null;
  const availableBytes = Math.round(limitBytes * 0.38);
  const neededBytes = 128 * 1024;
  return failure("memory", `JOIN needs ${neededBytes} bytes at once, and only ${availableBytes} bytes are left`, {
    memory: { step: "JOIN", neededBytes, availableBytes, limitBytes },
  });
}
