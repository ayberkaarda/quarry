// The compiled engine with types. It runs in a worker, and in tests also without one.
import type { PlanDocument } from "../plan/types.ts";
import type {
  Answer,
  Cell,
  ColumnInfo,
  ColumnStorage,
  CsvCheck,
  CsvDraft,
  CsvOptions,
  DoneStatements,
  EngineError,
  EngineInfo,
  PlanOptions,
  RunAnswer,
  RunOptions,
  RunResult,
  TableInfo,
} from "./api.ts";
import { countInUtf16 } from "./positions.ts";

/** What wasm/exports.cpp exports. */
interface Module {
  HEAPU8: Uint8Array;
  UTF8ToString(address: number): string;
  _quarry_version(): number;
  _quarry_reply(): number;
  _quarry_reply_size(): number;
  _quarry_argument(size: number): number;
  _quarry_open_sample(): number;
  _quarry_tables(): number;
  _quarry_storage(): number;
  _quarry_drop_table(): number;
  _quarry_add_csv(bytes: number): number;
  _quarry_csv_bytes(file: number): number;
  _quarry_inspect_csv(file: number, delimiter: number, header: number): number;
  _quarry_check_csv(file: number): number;
  _quarry_keep_csv(file: number): number;
  _quarry_drop_csv(file: number): void;
  _quarry_prepare(rules: number): number;
  _quarry_run(rules: number, memory: number, withRows: number, keepOthers: number): number;
  _quarry_done(): number;
  _quarry_rows(result: number, begin: number, count: number): number;
  _quarry_free_result(result: number): void;
}

type Instantiate = (
  imports: WebAssembly.Imports,
  receive: (instance: WebAssembly.Instance, module: WebAssembly.Module) => void,
) => object;

export type CreateModule = (options: {
  instantiateWasm: Instantiate;
  isCancelled: () => boolean;
  onBytes: (bytes: number) => void;
}) => Promise<Module>;

/** The same number as in wasm/CMakeLists.txt. */
export const mostMemory = 2 * 1024 ** 3;

export const engineError = (code: EngineError["code"], message: string, hint: string | null = null): EngineError => ({
  code,
  message,
  hint,
  where: null,
  replacement: null,
  memory: null,
});

const encoder = new TextEncoder();
const decoder = new TextDecoder();

/** Every function but `addCsv` runs to its end. One that throws has ended the engine. */
export class Core {
  /** Asked every 20 milliseconds while a request runs. */
  isCancelled: () => boolean = () => false;
  /** How much of a CSV file `checkCsv` has read. */
  onShare: (share: number) => void = () => undefined;
  readonly #sizes = new Map<number, number>(); // of the CSV files
  #checked = 1; // the size of the one that is being checked
  readonly #module: Module;

  private constructor(module: Module) {
    this.#module = module;
  }

  static async start(create: CreateModule, compiled: WebAssembly.Module): Promise<Core> {
    const module = await new Promise<Module>((resolve, reject) => {
      create({
        instantiateWasm: (imports, receive) => {
          WebAssembly.instantiate(compiled, imports).then((instance) => {
            receive(instance, compiled);
          }, reject);
          return {};
        },
        isCancelled: () => core.isCancelled(),
        onBytes: (bytes) => {
          core.onShare(bytes / core.#checked);
        },
      }).then(resolve, reject);
    });
    // The engine asks for it only while a request runs.
    const core = new Core(module);
    return core;
  }

  info(): EngineInfo {
    const version = this.#module.UTF8ToString(this.#module._quarry_version());
    return { version, threads: 1, mostMemoryBytes: mostMemory };
  }

  // Tables
  openSample = () => this.#ask<TableInfo[]>((module) => module._quarry_open_sample());
  tables = () => this.#ask<TableInfo[]>((module) => module._quarry_tables());
  storage = (table: string) => this.#ask<ColumnStorage[]>((module) => module._quarry_storage(), [table]);
  dropTable = (table: string) => this.#ask<null>((module) => module._quarry_drop_table(), [table]);

  // CSV files
  /** Reads a file in pieces. Between them others can work, and `goOn` can stop it. */
  async addCsv(file: File, goOn: (share: number) => boolean): Promise<Answer<number>> {
    if (file.size >= mostMemory)
      return { ok: false, error: engineError("memory", "the file has no room in the memory of this page") };
    const id = this.#ask<number>((module) => module._quarry_add_csv(file.size), [file.name]);
    if (!id.ok) return id;
    this.#sizes.set(id.value, file.size);
    const stop = (error: EngineError): Answer<number> => {
      this.dropCsv(id.value);
      return { ok: false, error };
    };
    const piece = 4 * 1024 * 1024;
    for (let begin = 0; begin < file.size; begin += piece) {
      if (!goOn(begin / file.size)) return stop(engineError("cancelled", "reading the file was cancelled"));
      let bytes: ArrayBuffer;
      try {
        bytes = await file.slice(begin, begin + piece).arrayBuffer();
      } catch {
        const hint = "it may have been moved or changed; choose it again";
        return stop(engineError("file", `${file.name} cannot be read`, hint));
      }
      // Both can move when the memory grows.
      this.#module.HEAPU8.set(new Uint8Array(bytes), this.#module._quarry_csv_bytes(id.value) + begin);
    }
    return id;
  }
  inspectCsv(file: number, options: CsvOptions = {}): Answer<CsvDraft> {
    const { delimiter, header } = options;
    if (delimiter !== undefined && (delimiter.length !== 1 || delimiter.charCodeAt(0) > 127))
      return { ok: false, error: engineError("binding", "the separator has to be one character of ASCII") };
    const code = delimiter?.charCodeAt(0) ?? -1;
    return this.#ask((module) => module._quarry_inspect_csv(file, code, header === undefined ? -1 : Number(header)));
  }
  checkCsv(file: number, columns: readonly ColumnInfo[]): Answer<CsvCheck> {
    const texts = [...columns.map(({ name }) => name), ...columns.map(({ type }) => type)];
    this.#checked = this.#sizes.get(file) ?? 1;
    return this.#ask((module) => module._quarry_check_csv(file), texts);
  }
  keepCsv = (file: number, table: string) => this.#ask<TableInfo[]>((module) => module._quarry_keep_csv(file), [table]);
  dropCsv(file: number): void {
    this.#sizes.delete(file);
    this.#module._quarry_drop_csv(file);
  }

  // Queries
  prepare(text: string, options: PlanOptions = {}): Answer<PlanDocument> {
    const { disabledRules: rules = [], joinOrders: orders = [] } = options;
    return this.#ask((module) => module._quarry_prepare(rules.length), [text, ...rules, ...orders]);
  }
  run(text: string, options: RunOptions = {}): RunAnswer {
    const { disabledRules: rules = [], joinOrders: orders = [], memoryLimit, withRows = true, keepOthers } = options;
    // 0 would be no limit.
    const memory = typeof memoryLimit === "number" ? Math.max(1, Math.floor(memoryLimit)) : 0;
    const answer = this.#ask<RunResult>(
      (module) => module._quarry_run(rules.length, memory, Number(withRows), Number(keepOthers === true)),
      [text, ...rules, ...orders],
    );
    if (answer.ok) return answer;
    this.isCancelled = () => false; // not a part of what was cancelled
    const done = this.#ask<DoneStatements>((module) => module._quarry_done());
    // The memory of the failed statement is free, so this has room. Without an answer the page would show
    // tables that may be gone, so the engine counts as ended.
    if (!done.ok) throw new Error(done.error.message);
    return { ...answer, done: done.value };
  }
  rows(result: number, begin: number, count: number): Answer<Cell[][]> {
    const whole = (number: number) => Math.max(0, Math.min(Math.floor(number) || 0, 0xffffffff));
    return this.#ask((module) => module._quarry_rows(result, whole(begin), whole(count)));
  }
  freeResult(result: number): void {
    this.#module._quarry_free_result(result);
  }

  /** The first text is the one that places in the answer belong to. */
  #ask<T>(request: (module: Module) => number, texts: readonly string[] = []): Answer<T> {
    const module = this.#module;
    for (const text of texts) {
      const bytes = encoder.encode(text);
      const place = module._quarry_argument(bytes.length);
      if (place === 0) return { ok: false, error: engineError("memory", "no memory") };
      module.HEAPU8.set(bytes, place);
    }
    const ok = request(module) === 1;
    const begin = module._quarry_reply();
    const reply = decoder.decode(module.HEAPU8.subarray(begin, begin + module._quarry_reply_size()));
    if (reply === "") return { ok: false, error: engineError("memory", "no memory") };
    const value: unknown = JSON.parse(reply);
    countInUtf16(value, texts[0] ?? "");
    return ok ? { ok, value: value as T } : { ok, error: value as EngineError };
  }
}
