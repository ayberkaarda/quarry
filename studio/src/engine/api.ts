/**
 * What the page can ask the engine. `createEngine` in client.ts gives a `StudioEngine`.
 *
 * - The engine runs in a worker, so nothing here blocks the page. Requests wait for each other, in the
 *   order in which they were made. Only `cancel` overtakes the one that runs.
 * - Nothing throws or rejects. What can go wrong comes back as an `EngineError`.
 * - Rows stay in the worker. `rows` copies the ones that are shown.
 * - Every position in a text counts UTF-16 units, as JavaScript does, so `text.slice(begin, end)` is the
 *   part that is meant. This is also true for the documents of plans that come from here.
 * - All messages, hints and descriptions of the engine are English. Whoever translates them uses the codes.
 * - While a query runs the worker reads a `blob:` address of this page to see a cancel. No request
 *   leaves the browser for that. A test that lists requests has to allow `blob:`.
 *
 * Changes of this file since it was first used are listed here:
 * - The description of `MemoryNeed`: `neededBytes` is the least that was needed.
 * - `cancel` also ends the requests that wait, and the state is "busy" as soon as one of them waits.
 * - `run` gives a `RunAnswer`: also after an error it says what was done, and which tables there are now.
 * - `RunResult` has `statements` and `explained`, and EXPLAIN has a `plan`.
 * - Plans have version 4: `side`, `table` and `limit` of a step, `ending` and `leftOut` of what it did, `table` of a
 *   relation, and `exhaustive` of joins.
 */
import type { Place, PlanDocument, RuleName } from "../plan/types.ts";

/** Either the value or the reason why there is none. */
export type Answer<T> = { ok: true; value: T } | { ok: false; error: EngineError };

export type ErrorCode =
  /** The text is no SQL. */
  | "syntax"
  /** SQL that this engine does not run. */
  | "unsupported"
  /** Unknown or ambiguous names, wrong types. */
  | "binding"
  /** A number does not fit its type. */
  | "overflow"
  /** A text is no number, date or boolean. */
  | "conversion"
  | "division by zero"
  /** A subquery that is used as a value gave more than one row. */
  | "cardinality"
  /** A fixed limit of the engine, such as the rows of a result or the length of a query. */
  | "limit"
  /** The memory limit or the memory of the tab is used up. The tables are as they were. */
  | "memory"
  /** Somebody called `cancel`. */
  | "cancelled"
  /** A file cannot be read. */
  | "file"
  /** A file was read, but its content is wrong. */
  | "damaged"
  /** The engine could not be loaded, or has stopped. See `EngineState`. */
  | "engine";

export interface EngineError {
  code: ErrorCode;
  /** One sentence without a full stop at the end. */
  message: string;
  /** What can be done about it. */
  hint: string | null;
  /** The part of the query that is meant. */
  where: Place | null;
  /** A text that can take the place of `where`, such as the closest name of a column. */
  replacement: string | null;
  /** Only with the code "memory", and only if the query had a memory limit. */
  memory: MemoryNeed | null;
}

/** Why a memory limit was too small. */
export interface MemoryNeed {
  /** The kind of step that stopped: "JOIN", "GROUP BY", "ORDER BY" or "DISTINCT". */
  step: string;
  /**
   * The least that the step needed at once. Without files for what has no room, as here, the step stops where
   * its memory ends, and nobody knows how much would have been enough: then it is one byte more than there was.
   */
  neededBytes: number;
  /** What the step could have of the limit. */
  availableBytes: number;
  limitBytes: number;
}

// ---- The engine

export type EngineState =
  /** It is being downloaded and started. `total` is null if the server does not say it. */
  | { phase: "starting"; loadedBytes: number; totalBytes: number | null }
  | { phase: "ready" }
  /** A request runs, or waits behind a short one that is not shown. `cancel` ends both. */
  | { phase: "busy"; request: "sample" | "csv" | "prepare" | "run" }
  /** `cancel` was called, and the request has not stopped yet. */
  | { phase: "cancelling" }
  /** It could not be started, for example without a network. `restart` tries again. */
  | { phase: "failed"; error: EngineError }
  /** It had to be ended, and a new one is needed: call `restart`. */
  | { phase: "stopped"; notice: StoppedNotice };

/** The engine has ended with all that was in it. */
export interface StoppedNotice {
  /** "cancel": a request did not stop in time. "crash": it ended by itself, which is a mistake in it. */
  reason: "cancel" | "crash";
  /** The tables that are gone. The sample can be opened again, and CSV files loaded again. */
  lostTables: TableInfo[];
  detail: string;
}

export interface EngineInfo {
  /** Such as "0.1.0". */
  version: string;
  /** Always 1 in the browser. */
  threads: number;
  /** The most memory that the engine can have in this tab. */
  mostMemoryBytes: number;
}

export interface StudioEngine {
  // The state, made for useSyncExternalStore: the object only changes when something has changed.
  getState(): EngineState;
  /** Calls the listener after every change. The result ends that. */
  subscribe(listener: () => void): () => void;

  /** Waits until the engine is there. `createEngine` has begun to load it. */
  info(): Promise<Answer<EngineInfo>>;
  /** A new engine without tables, after "failed" or "stopped". Results of the old one are gone. */
  restart(): Promise<Answer<EngineInfo>>;

  // Tables
  /** Makes the tables of the sample. They replace tables with the same names. */
  openSample(): Promise<Answer<TableInfo[]>>;
  tables(): Promise<Answer<TableInfo[]>>;
  /** How the columns of a table are stored in a file, computed now. It takes a moment for large tables. */
  storage(table: string): Promise<Answer<ColumnStorage[]>>;
  dropTable(table: string): Promise<Answer<null>>;

  // CSV files, in three steps: look at the file, try all rows, keep the table.
  /** Reads the file and guesses separator, header, names and types from the first records. */
  inspectCsv(file: File, options?: CsvOptions, onProgress?: (progress: Progress) => void): Promise<Answer<CsvDraft>>;
  /** Looks at the same file with other options, without reading it again. */
  reinspectCsv(draft: number, options: CsvOptions): Promise<Answer<CsvDraft>>;
  /** Reads every record with these columns. Nothing is a table yet. Can be repeated with other types. */
  checkCsv(draft: number, columns: ColumnInfo[], onProgress?: (progress: Progress) => void): Promise<Answer<CsvCheck>>;
  /** Makes a table of the rows that fit in the last check. The draft is gone after that. */
  keepCsv(draft: number, table: string): Promise<Answer<TableInfo>>;
  /** Forgets the file. */
  dropCsv(draft: number): Promise<Answer<null>>;

  // Queries
  /**
   * The stages of one query without running it: `syntax`, then `decisions.written` (the logical plan), then
   * `before` and `after` of each rule in `decisions.rules`, then `steps` (the plan that would run).
   */
  prepare(text: string, options?: PlanOptions): Promise<Answer<PlanDocument>>;
  /**
   * Runs statements separated by semicolons until one fails or is cancelled. What the ones before it have
   * changed stays, and `done` of the answer says what that is.
   */
  run(text: string, options?: RunOptions): Promise<RunAnswer>;
  /**
   * Stops the request that runs and all that wait at this moment, so one call ends everything that belongs to
   * a run. Each of them gives an error with the code "cancelled". The statement that was stopped has changed no table.
   * Requests that only tidy up or read what is there are still done: `tables`, `rows`, `freeResult`, `dropCsv`
   * and `dropTable`. What is asked after the call is not cancelled, so whoever asks for one thing after another
   * has to look whether the one before was cancelled.
   */
  cancel(): Promise<CancelOutcome>;

  // Rows of a result
  /** Rows from `begin` on, at most `mostRowsAtOnce`. Fewer at the end. */
  rows(result: number, begin: number, count: number): Promise<Answer<Cell[][]>>;
  /** Gives the memory of a result back. A run does it for the results before it unless `keepOthers` is set. */
  freeResult(result: number): Promise<Answer<null>>;

  /** Ends the worker. Nothing can be asked after that. */
  dispose(): void;
}

export const mostRowsAtOnce = 10_000;

/** How much of a file has been read. */
export interface Progress {
  phase: "reading" | "checking";
  /** From 0 to 1. */
  share: number;
}

export interface CancelOutcome {
  /**
   * "cancelled": a request has stopped, or did not begin. "finished": the only one was at its end already. "idle":
   * there was none.
   * "stopped": the engine had to be ended; the state is "stopped" then and says what is lost.
   */
  kind: "cancelled" | "finished" | "idle" | "stopped";
  /** From the call to the end of the request. */
  milliseconds: number;
}

// ---- Tables

export interface ColumnInfo {
  name: string;
  /** As in SQL: BOOLEAN, INTEGER, BIGINT, DECIMAL(9,2), DOUBLE, VARCHAR, DATE or TIMESTAMP. */
  type: string;
}

export interface TableInfo {
  name: string;
  rows: number;
  columns: ColumnInfo[];
  /** Where it came from. "query" is CREATE TABLE. */
  origin: "sample" | "csv" | "query";
}

/** How one column would be stored in a file. */
export interface ColumnStorage {
  column: string;
  type: string;
  /** Such as "dictionary" or "run length"; more than one, separated by commas, if parts differ. */
  encoding: string;
  /** Why the writer took it. */
  reason: string;
  nulls: number;
  /** An estimate. */
  distinct: number | null;
  plainBytes: number;
  storedBytes: number;
}

// ---- CSV

export interface CsvOptions {
  /** One character. Without it, it is found from the first records. */
  delimiter?: string;
  /** Whether the first record has the names of the columns. Without it, it is guessed. */
  header?: boolean;
}

/** What a file looks like. */
export interface CsvDraft {
  id: number;
  fileName: string;
  bytes: number;
  delimiter: string;
  header: boolean;
  /** Names and guessed types. Any of them can be changed for `checkCsv`. */
  columns: ColumnInfo[];
  /** A name for the table, made from the name of the file, that no other table has. */
  tableName: string;
  /** How many records decided about the types. */
  sampledRecords: number;
  /** The first records without the header. An empty field is null. Line breaks inside of quotes are kept. */
  preview: Cell[][];
}

/** What came out of reading the whole file. */
export interface CsvCheck {
  /** Rows that fit. */
  goodRows: number;
  /** Rows that do not fit. */
  badRows: number;
  /** The first ones of them, at most 1,000. */
  bad: BadRow[];
  lines: number;
  blankLines: number;
}

/** A record that does not fit. */
export interface BadRow {
  /** The line in the file where the record begins, from 1. */
  line: number;
  /** Null if the record itself is wrong, for example because fields are missing. */
  column: string | null;
  /** The type of the column, or how many fields there should be. */
  expected: string;
  /** The field, or what there was instead. Long ones are cut. */
  value: string;
  reason: string;
  hint: string | null;
  /** The record as it is in the file. Long ones are cut. */
  record: string;
}

// ---- Queries

export interface PlanOptions {
  /** Rules that are off. Results never change. */
  disabledRules?: RuleName[];
  /**
   * Orders of joins to use instead of the best ones, each one an `order` from `decisions.joins[].orders`.
   * Not together with the rule "join-order" off.
   */
  joinOrders?: string[];
}

export interface RunOptions extends PlanOptions {
  /**
   * The bytes that joins, aggregates and sorts may use together. Null or nothing is no limit. Files for what
   * has no room exist only in the native engine, so here a query with a limit that is too small fails.
   */
  memoryLimit?: number | null;
  /** False if only the time and the plan are wanted, as for comparing orders of joins. Then `result` is null. */
  withRows?: boolean;
  /** Keep the results of earlier runs. */
  keepOthers?: boolean;
}

/** The value, or the error and what was done before it. */
export type RunAnswer = { ok: true; value: RunResult } | { ok: false; error: EngineError; done: DoneStatements };

/** What the statements before the one that failed have done. It stays. */
export interface DoneStatements {
  /** How many there were. */
  statements: number;
  /** What those without rows say, such as "table t created with 3 rows". */
  messages: string[];
  /** All tables as they are now. Empty if the engine has stopped. */
  tables: TableInfo[];
}

export interface RunResult {
  /** How many statements there were. */
  statements: number;
  /** What the statements without rows say, such as "table t created with 3 rows". */
  messages: string[];
  /** The rows of the last query. */
  result: ResultInfo | null;
  /**
   * The plan of the last query with what each step did, and the timeline of the one worker. After EXPLAIN it is the
   * plan of the explained query, and `measured` is null if that did not run.
   */
  plan: PlanDocument | null;
  /** Whether the last query was an EXPLAIN. Then the rows of `result` are its text, and not the rows of the query. */
  explained: boolean;
  /** The tables, if a statement has changed them. */
  tables: TableInfo[] | null;
  /** The time of all statements, with parsing and planning. */
  milliseconds: number;
}

export interface ResultInfo {
  /** For `rows` and `freeResult`. */
  id: number;
  columns: ColumnInfo[];
  rowCount: number;
}

/** A value as text, the same as the command line writes it, or null for NULL. */
export type Cell = string | null;

// ---- Sample

/** A query for the sample tables. Titles and explanations belong to the page, by `id`. */
export interface SampleQuery {
  id: string;
  sql: string;
  /** What is worth seeing in its plan. */
  shows: "first look" | "wrong estimate" | "slow as written" | "rewrites" | "large result" | "long run";
}

// ---- Files with plans

/**
 * document.ts has `readPlanDocument(source: File | string): Promise<Answer<PlanDocument>>`. It opens a file that
 * the command line has written with `EXPLAIN (ANALYZE, FORMAT JSON)`, and needs no engine. Files of other
 * programs or with other versions give an error with the code "damaged", and those that are too large to be shown or
 * cannot be read one with the code "file".
 */
export type ReadPlanDocument = (source: File | string) => Promise<Answer<PlanDocument>>;
