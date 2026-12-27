import type {
  Answer,
  ColumnInfo,
  ColumnStorage,
  CsvCheck,
  CsvDraft,
  CsvOptions,
  EngineError,
  Progress,
  StudioEngine,
  TableInfo,
} from "../engine/api.ts";

/** Where somebody is on the way from a file to a table. */
export type CsvFlow =
  | { is: "reading"; fileName: string; share: number }
  /** The guessed types can be changed. */
  | {
      is: "types";
      draft: CsvDraft;
      columns: ColumnInfo[];
      table: string;
      /** While all rows are read. */
      checking: number | null;
      error: EngineError | null;
    }
  /** Some rows do not fit, and somebody has to decide. */
  | { is: "bad"; draft: CsvDraft; columns: ColumnInfo[]; table: string; check: CsvCheck; error: EngineError | null }
  | {
      is: "loaded";
      draft: CsvDraft;
      columns: ColumnInfo[];
      check: CsvCheck;
      table: TableInfo;
      /** Nothing while the columns are measured. */
      storage: Answer<ColumnStorage[]> | null;
      /** The rows that were left out are shown. */
      showBad: boolean;
    }
  | { is: "failed"; fileName: string; error: EngineError };

/** The three steps of the engine for a CSV file: look at it, try all rows, keep the table. */
export function createCsv(
  engine: StudioEngine,
  get: () => CsvFlow | null,
  set: (flow: CsvFlow | null) => void,
  setTables: (tables: TableInfo[]) => void,
) {
  /** Counts up with each file, so that an answer for an earlier one is not taken for this one. */
  let turn = 0;

  async function keep(flow: Extract<CsvFlow, { is: "types" | "bad" }>, check: CsvCheck): Promise<void> {
    const mine = turn;
    const answer = await engine.keepCsv(flow.draft.id, flow.table);
    // The table is there, also if somebody has left the page in the meantime.
    if (answer.ok) await readTables();
    if (mine !== turn) return;
    if (!answer.ok) {
      const { draft, columns, table } = flow;
      if (flow.is === "bad") set({ ...flow, error: answer.error });
      else set({ is: "types", draft, columns, table, checking: null, error: answer.error });
      return;
    }
    const { draft, columns } = flow;
    set({ is: "loaded", draft, columns, check, table: answer.value, storage: null, showBad: false });
    await measure();
  }
  async function readTables(): Promise<void> {
    const tables = await engine.tables();
    if (tables.ok) setTables(tables.value);
  }
  /** Asks how the columns are stored. Somebody who cancels a query then also ends this. */
  async function measure(): Promise<void> {
    const flow = get();
    if (flow?.is !== "loaded") return;
    const mine = turn;
    if (flow.storage) set({ ...flow, storage: null });
    const storage = await engine.storage(flow.table.name);
    const now = get();
    if (mine === turn && now?.is === "loaded") set({ ...now, storage });
  }
  /** Forgets what the engine still has of a file. */
  async function drop(flow: CsvFlow | null): Promise<void> {
    if (flow?.is === "types" && flow.checking !== null) await engine.cancel();
    if (flow?.is === "types" || flow?.is === "bad") await engine.dropCsv(flow.draft.id);
    if (flow?.is === "reading") await engine.cancel();
  }

  return {
    async open(file: File) {
      const mine = ++turn;
      const fileName = file.name;
      const before = get();
      set({ is: "reading", fileName, share: 0 });
      await drop(before);
      if (mine !== turn) return;
      const answer: Answer<CsvDraft> = await engine.inspectCsv(file, {}, (progress: Progress) => {
        if (mine === turn && get()?.is === "reading") set({ is: "reading", fileName, share: progress.share });
      });
      if (mine !== turn) {
        if (answer.ok) await engine.dropCsv(answer.value.id);
        return;
      }
      if (!answer.ok) {
        set({ is: "failed", fileName, error: answer.error });
        return;
      }
      const draft = answer.value;
      set({ is: "types", draft, columns: draft.columns, table: draft.tableName, checking: null, error: null });
    },

    /** Reads the first records again with another separator or without names. */
    async reinspect(options: CsvOptions) {
      const flow = get();
      if (flow?.is !== "types" || flow.checking !== null) return;
      const mine = turn;
      const answer = await engine.reinspectCsv(flow.draft.id, options);
      const now = get();
      if (mine !== turn || now?.is !== "types") return;
      if (!answer.ok) set({ ...now, error: answer.error });
      else set({ ...now, draft: answer.value, columns: answer.value.columns, error: null });
    },

    setType(index: number, type: string) {
      const flow = get();
      if (flow?.is !== "types") return;
      const columns = flow.columns.map((column, at) => (at === index ? { ...column, type } : column));
      set({ ...flow, columns, error: null });
    },
    setTable(table: string) {
      const flow = get();
      if (flow?.is === "types") set({ ...flow, table, error: null });
    },

    /** Reads all rows, and keeps the table if every one of them fits. */
    async load() {
      const flow = get();
      if (flow?.is !== "types" || flow.checking !== null) return;
      const mine = turn;
      set({ ...flow, checking: 0, error: null });
      const answer = await engine.checkCsv(flow.draft.id, flow.columns, (progress) => {
        const now = get();
        if (mine === turn && now?.is === "types") set({ ...now, checking: progress.share });
      });
      if (mine !== turn) return;
      if (!answer.ok) set({ ...flow, checking: null, error: answer.error });
      else if (answer.value.badRows > 0) {
        const { draft, columns, table } = flow;
        set({ is: "bad", draft, columns, table, check: answer.value, error: null });
      } else await keep(flow, answer.value);
    },
    /** Loads the rows that fit after somebody has seen the other ones. */
    async loadGood() {
      const flow = get();
      if (flow?.is === "bad") await keep(flow, flow.check);
    },
    back: () => {
      const flow = get();
      if (flow?.is !== "bad") return;
      const { draft, columns, table } = flow;
      set({ is: "types", draft, columns, table, checking: null, error: null });
    },
    toggleBad: () => {
      const flow = get();
      if (flow?.is === "loaded") set({ ...flow, showBad: !flow.showBad });
    },
    /** Forgets the file. A table that was made of it stays. */
    async close() {
      const flow = get();
      turn += 1;
      set(null);
      await drop(flow);
    },
    measure,
  };
}
