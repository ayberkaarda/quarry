// The real engine for tests, without a worker.
import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { pathToFileURL } from "node:url";
import type { Answer, EngineError } from "./api.ts";
import { Core, type CreateModule } from "./core.ts";

const root = join(import.meta.dirname, "../../..");
export const engineFolder = join(process.env["QUARRY_BUILD"] ?? join(root, "build"), "browser/wasm");

export async function startCore(): Promise<Core> {
  const script = join(engineFolder, "quarry.mjs");
  if (!existsSync(script)) throw new Error("the engine is missing, run `just browser` first");
  const { default: create } = (await import(/* @vite-ignore */ pathToFileURL(script).href)) as { default: CreateModule };
  return Core.start(create, await WebAssembly.compile(readFileSync(join(engineFolder, "quarry.wasm"))));
}

export function valueOf<T>(answer: Answer<T>): T {
  if (!answer.ok) throw new Error(`${answer.error.code}: ${answer.error.message}`);
  return answer.value;
}
export function errorOf(answer: Answer<unknown>): EngineError {
  if (answer.ok) throw new Error("an error was expected");
  return answer.error;
}
