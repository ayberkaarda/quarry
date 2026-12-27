// What the page and the worker send to each other.
import type { Answer, ColumnInfo, CsvOptions, EngineInfo, PlanOptions, RunOptions, TableInfo } from "./api.ts";

/** One request at a time: the page sends the next one after the reply. */
export type Request =
  | { ask: "sample" }
  | { ask: "tables" }
  | { ask: "storage"; table: string }
  | { ask: "dropTable"; table: string }
  | { ask: "inspectCsv"; file: File; options: CsvOptions }
  | { ask: "reinspectCsv"; draft: number; options: CsvOptions }
  | { ask: "checkCsv"; draft: number; columns: ColumnInfo[] }
  | { ask: "keepCsv"; draft: number; table: string }
  | { ask: "dropCsv"; draft: number }
  | { ask: "prepare"; text: string; options: PlanOptions }
  | { ask: "run"; text: string; options: RunOptions }
  | { ask: "rows"; result: number; begin: number; count: number }
  | { ask: "freeResult"; result: number };

export type ToWorker =
  | { is: "start"; address: string }
  /** The request is cancelled as soon as there is nothing at the address `ticket` any more. */
  | { is: "request"; ticket: string; request: Request };

export type FromWorker =
  | { is: "loading"; loadedBytes: number; totalBytes: number | null }
  | { is: "started"; answer: Answer<EngineInfo> }
  | { is: "progress"; share: number }
  /** `tables` if they may have changed. */
  | { is: "reply"; answer: Answer<unknown>; tables: TableInfo[] | null }
  /** The engine cannot be used any more. */
  | { is: "crashed"; detail: string };
