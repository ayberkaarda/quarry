// The engine runs here, so that a long query does not stop the page.
import { expose } from "comlink";
import { loadEngine, type Engine } from "./engine.ts";

let engine: Promise<Engine> | undefined;

const api = {
  async open(address: string): Promise<string> {
    engine ??= loadEngine(address);
    return (await engine).version();
  },
};

export type WorkerApi = typeof api;

expose(api);
