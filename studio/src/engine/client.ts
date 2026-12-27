// The engine for the page: one worker, requests one after another, and the state that the page shows.
import {
  mostRowsAtOnce,
  type Answer,
  type CancelOutcome,
  type CsvDraft,
  type EngineError,
  type EngineInfo,
  type EngineState,
  type Progress,
  type RunAnswer,
  type StudioEngine,
  type TableInfo,
} from "./api.ts";
import { engineError } from "./core.ts";
import type { FromWorker, Request, ToWorker } from "./protocol.ts";

export interface EngineOptions {
  /** Where quarry.mjs is, with quarry.wasm next to it. Without it, in the folder engine/ next to the page. */
  address?: string;
  /** How long a request may take to stop after `cancel` before the worker is ended, with all tables. */
  patienceMs?: number;
}

interface Waiting {
  request: Request;
  onProgress: ((progress: Progress) => void) | undefined;
  resolve: (answer: Answer<unknown>) => void;
}
interface Running extends Waiting {
  /** Taking this address back cancels the request. */
  ticket: string;
  /** When it was cancelled, and who waits for that. */
  cancelledAt: number | null;
  watchers: ((kind: CancelOutcome["kind"]) => void)[];
}

/** Requests that a person waits for, and what the state calls them. */
const shown: Partial<Record<Request["ask"], Extract<EngineState, { phase: "busy" }>["request"]>> = {
  sample: "sample",
  inspectCsv: "csv",
  reinspectCsv: "csv",
  checkCsv: "csv",
  keepCsv: "csv",
  prepare: "prepare",
  run: "run",
};

/** Requests that `cancel` does not end while they wait. They are short, and somebody relies on them. */
const always: readonly Request["ask"][] = ["tables", "rows", "freeResult", "dropCsv", "dropTable"];

const failure = (error: EngineError): { ok: false; error: EngineError } => ({ ok: false, error });
const createWorker = () => new Worker(new URL("./worker.ts", import.meta.url), { type: "module" });

class Client implements StudioEngine {
  readonly #address: string;
  readonly #patience: number;
  readonly #listeners = new Set<() => void>();
  #state: EngineState = { phase: "starting", loadedBytes: 0, totalBytes: null };
  #worker: Worker | null = null;
  #started: Promise<Answer<EngineInfo>>;
  #finishStart: (answer: Answer<EngineInfo>) => void = () => undefined;
  #queue: Waiting[] = [];
  #running: Running | null = null;
  #tables: TableInfo[] = [];

  constructor({ address, patienceMs = 5_000 }: EngineOptions) {
    this.#address = address ?? new URL("engine/quarry.mjs", document.baseURI).href;
    this.#patience = patienceMs;
    this.#started = this.#start();
  }

  // The state
  getState = () => this.#state;
  subscribe = (listener: () => void) => {
    this.#listeners.add(listener);
    return () => void this.#listeners.delete(listener);
  };
  #set(state: EngineState): void {
    this.#state = state;
    for (const listener of [...this.#listeners]) listener();
  }

  // The worker
  info = () => this.#started;
  restart = () => {
    this.#end(engineError("engine", "the engine was started again"));
    this.#set({ phase: "starting", loadedBytes: 0, totalBytes: null });
    this.#started = this.#start();
    return this.#started;
  };
  dispose = () => {
    this.#end(engineError("engine", "the engine was ended"));
    this.#listeners.clear();
  };

  #start(): Promise<Answer<EngineInfo>> {
    const started = new Promise<Answer<EngineInfo>>((resolve) => {
      this.#finishStart = resolve;
    });
    const worker = createWorker();
    this.#worker = worker;
    worker.addEventListener("message", (event: MessageEvent<FromWorker>) => {
      if (this.#worker === worker) this.#receive(event.data);
    });
    worker.addEventListener("error", (event) => {
      if (this.#worker !== worker) return;
      const detail = event.message || "the worker could not be loaded";
      if (this.#state.phase === "starting") this.#fail(engineError("engine", `the engine could not be loaded: ${detail}`));
      else this.#stop("crash", detail);
    });
    this.#post({ is: "start", address: this.#address });
    return started;
  }
  #post(message: ToWorker): void {
    this.#worker?.postMessage(message);
  }

  #receive(message: FromWorker): void {
    switch (message.is) {
      case "loading":
        this.#set({ phase: "starting", loadedBytes: message.loadedBytes, totalBytes: message.totalBytes });
        return;
      case "started":
        if (!message.answer.ok) {
          this.#fail(message.answer.error);
          return;
        }
        this.#set({ phase: "ready" });
        this.#finishStart(message.answer);
        this.#next();
        this.#show();
        return;
      case "progress": {
        const phase = this.#running?.request.ask === "inspectCsv" ? "reading" : "checking";
        this.#running?.onProgress?.({ phase, share: Math.min(1, message.share) });
        return;
      }
      case "reply": {
        if (message.tables) this.#tables = message.tables;
        const running = this.#running;
        if (!running) return;
        const { answer } = message;
        this.#finish(running, answer, !answer.ok && answer.error.code === "cancelled" ? "cancelled" : "finished");
        this.#next();
        this.#show();
        return;
      }
      case "crashed":
        this.#stop("crash", message.detail);
        return;
    }
  }

  /** Shows the first request that a person waits for, even if a short one is before it. */
  #show(): void {
    const { phase } = this.#state;
    if (phase !== "ready" && phase !== "busy" && phase !== "cancelling") return;
    if (phase === "cancelling" && this.#running?.cancelledAt != null) return;
    const all = this.#running ? [this.#running, ...this.#queue] : this.#queue;
    const request = all.map((waiting) => shown[waiting.request.ask]).find((name) => name !== undefined);
    if (request && !(this.#state.phase === "busy" && this.#state.request === request)) this.#set({ phase: "busy", request });
    if (!request && phase !== "ready") this.#set({ phase: "ready" });
  }

  /** Forgets the worker and answers everybody who waits. */
  #end(error: EngineError): void {
    this.#worker?.terminate();
    this.#worker = null;
    this.#tables = [];
    this.#finishStart(failure(error));
    const queue = this.#queue;
    this.#queue = [];
    if (this.#running) {
      this.#finish(this.#running, this.#refusal(this.#running.request, error), "stopped");
    }
    for (const waiting of queue) this.#refuse(waiting, error);
  }
  #fail(error: EngineError): void {
    this.#end(error);
    this.#set({ phase: "failed", error });
  }
  #stop(reason: "cancel" | "crash", detail: string): void {
    const lostTables = this.#tables;
    const message = reason === "cancel" ? "the engine had to be ended to cancel" : "the engine has stopped";
    this.#end(engineError("engine", message, "start it again; its tables are lost"));
    this.#set({ phase: "stopped", notice: { reason, lostTables, detail } });
  }

  // Requests
  /** The answer to a request that has done nothing. */
  #refusal(request: Request, error: EngineError): Answer<unknown> {
    if (request.ask !== "run") return failure(error);
    const answer: RunAnswer = { ...failure(error), done: { statements: 0, messages: [], tables: this.#tables } };
    return answer;
  }
  #refuse({ request, resolve }: Waiting, error: EngineError): void {
    resolve(this.#refusal(request, error));
  }
  #ask<T>(request: Request, onProgress?: (progress: Progress) => void): Promise<Answer<T>> {
    return new Promise((resolve) => {
      const waiting = { request, onProgress, resolve: resolve as Waiting["resolve"] };
      if (this.#state.phase === "failed") {
        this.#refuse(waiting, this.#state.error);
      } else if (!this.#worker) {
        this.#refuse(waiting, engineError("engine", "the engine has stopped", "start it again"));
      } else {
        this.#queue.push(waiting);
        this.#next();
        this.#show();
      }
    });
  }
  #next(): void {
    if (this.#running || this.#state.phase === "starting") return;
    const waiting = this.#queue.shift();
    if (!waiting) return;
    const ticket = URL.createObjectURL(new Blob(["go on"], { type: "text/plain" }));
    this.#running = { ...waiting, ticket, cancelledAt: null, watchers: [] };
    this.#post({ is: "request", ticket, request: waiting.request });
  }
  #finish(running: Running, answer: Answer<unknown>, kind: CancelOutcome["kind"]): void {
    this.#running = null;
    URL.revokeObjectURL(running.ticket);
    running.resolve(answer);
    for (const watcher of running.watchers) watcher(kind);
  }

  cancel = (): Promise<CancelOutcome> => {
    const begin = performance.now();
    const waiting = this.#queue.filter(({ request }) => !always.includes(request.ask));
    this.#queue = this.#queue.filter(({ request }) => always.includes(request.ask));
    for (const one of waiting) this.#refuse(one, engineError("cancelled", "the request was cancelled"));
    const running = this.#running;
    if (!running) {
      this.#show();
      return Promise.resolve({ kind: waiting.length > 0 ? "cancelled" : "idle", milliseconds: performance.now() - begin });
    }
    const outcome = new Promise<CancelOutcome>((resolve) => {
      running.watchers.push((kind) => {
        const some = kind === "finished" && waiting.length > 0;
        resolve({ kind: some ? "cancelled" : kind, milliseconds: performance.now() - begin });
      });
    });
    if (running.cancelledAt === null && !always.includes(running.request.ask)) {
      running.cancelledAt = begin;
      URL.revokeObjectURL(running.ticket);
      this.#set({ phase: "cancelling" });
      setTimeout(() => {
        if (this.#running === running)
          this.#stop("cancel", `the request did not stop within ${String(this.#patience / 1000)} seconds`);
      }, this.#patience);
    }
    return outcome;
  };

  openSample = () => this.#ask<TableInfo[]>({ ask: "sample" });
  tables = () => this.#ask<TableInfo[]>({ ask: "tables" });
  storage: StudioEngine["storage"] = (table) => this.#ask({ ask: "storage", table });
  dropTable: StudioEngine["dropTable"] = (table) => this.#ask({ ask: "dropTable", table });

  inspectCsv: StudioEngine["inspectCsv"] = (file, options = {}, onProgress) =>
    this.#ask<CsvDraft>({ ask: "inspectCsv", file, options }, onProgress);
  reinspectCsv: StudioEngine["reinspectCsv"] = (draft, options) => this.#ask({ ask: "reinspectCsv", draft, options });
  checkCsv: StudioEngine["checkCsv"] = (draft, columns, onProgress) =>
    this.#ask({ ask: "checkCsv", draft, columns }, onProgress);
  keepCsv: StudioEngine["keepCsv"] = async (draft, table) => {
    const tables = await this.#ask<TableInfo[]>({ ask: "keepCsv", draft, table });
    if (!tables.ok) return tables;
    const made = tables.value.find(({ name }) => name === table);
    return made ? { ok: true, value: made } : failure(engineError("engine", `there is no table ${table}`));
  };
  dropCsv: StudioEngine["dropCsv"] = (draft) => this.#ask({ ask: "dropCsv", draft });

  prepare: StudioEngine["prepare"] = (text, options = {}) => this.#ask({ ask: "prepare", text, options });
  run: StudioEngine["run"] = async (text, options = {}) =>
    (await this.#ask({ ask: "run", text, options })) as RunAnswer; // see #refusal and Core.run
  rows: StudioEngine["rows"] = (result, begin, count) =>
    this.#ask({ ask: "rows", result, begin, count: Math.min(count, mostRowsAtOnce) });
  freeResult: StudioEngine["freeResult"] = (result) => this.#ask({ ask: "freeResult", result });
}

/** Begins to load the engine at once. */
export function createEngine(options: EngineOptions = {}): StudioEngine {
  return new Client(options);
}
