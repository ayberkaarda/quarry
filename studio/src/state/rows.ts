import type { Cell, ResultInfo, StudioEngine } from "../engine/api.ts";

/** How many rows are asked for at once. */
const page = 200;
/** Pages that are kept. A result can have a million rows, and nobody looks at all of them. */
const kept = 24;

/** The rows of a result that somebody looks at. They are never part of the state of the page. */
export class ResultRows {
  readonly #engine: StudioEngine;
  readonly #result: ResultInfo;
  readonly #pages = new Map<number, Cell[][] | null>();
  readonly #listeners = new Set<() => void>();
  #version = 0;

  constructor(engine: StudioEngine, result: ResultInfo) {
    this.#engine = engine;
    this.#result = result;
  }

  get version(): number {
    return this.#version;
  }

  subscribe = (listener: () => void): (() => void) => {
    this.#listeners.add(listener);
    return () => {
      this.#listeners.delete(listener);
    };
  };

  /** The row, or nothing if it still has to come from the worker. */
  row(index: number): Cell[] | undefined {
    return this.#pages.get(Math.floor(index / page))?.[index % page];
  }

  /** Fetches what is missing between two rows. */
  want(begin: number, end: number): void {
    const last = Math.min(end, this.#result.rowCount) - 1;
    for (let number = Math.floor(begin / page); number <= Math.floor(last / page); number += 1) {
      if (this.#pages.has(number)) continue;
      this.#pages.set(number, null);
      void this.#fetch(number);
    }
  }

  /** Fetches the first rows. With them the table has its widths from the beginning. */
  async begin(): Promise<void> {
    if (this.#result.rowCount === 0) return;
    this.#pages.set(0, null);
    await this.#fetch(0);
  }

  async #fetch(number: number): Promise<void> {
    const answer = await this.#engine.rows(this.#result.id, number * page, page);
    if (answer.ok) this.#pages.set(number, answer.value);
    else this.#pages.delete(number);
    for (const old of this.#pages.keys()) {
      if (this.#pages.size <= kept) break;
      if (old !== number) this.#pages.delete(old);
    }
    this.#version += 1;
    if (answer.ok) for (const listener of this.#listeners) listener();
  }
}
