// Plans of the command line that `just engine` has built, for the tables of the page.
import { execFileSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { PlanDocument } from "../src/plan/types.ts";

const windows = process.platform === "win32";
const build = join(process.env["QUARRY_BUILD"] ?? join(import.meta.dirname, "../../build"), windows ? "windows" : "linux");
const program = process.env["QUARRY"] ?? join(build, "cli", windows ? "quarry.exe" : "quarry");

/** Gives `work` a function that runs a query with options of the command line and returns its plan. */
export function withSample(work: (plan: (sql: string, ...options: string[]) => PlanDocument) => void): void {
  const folder = mkdtempSync(join(tmpdir(), "quarry-"));
  const database = join(folder, "sample.qry");
  const quarry = (...options: string[]) =>
    execFileSync(program, [database, ...options], { encoding: "utf8", maxBuffer: 1 << 28 });
  try {
    quarry("--sample", "-c", "SELECT 1;");
    work((sql, ...options) => JSON.parse(quarry(...options, "-c", `EXPLAIN (ANALYZE, FORMAT JSON) ${sql}`)) as PlanDocument);
  } finally {
    rmSync(folder, { recursive: true });
  }
}

/** The run in the middle of many, so that nothing that happened to a single one is shown. */
export function middleOf(runs: number, run: () => PlanDocument): PlanDocument {
  const time = (plan: PlanDocument) => plan.measured?.milliseconds ?? 0;
  const plans = Array.from({ length: runs }, run).sort((a, b) => time(a) - time(b));
  const middle = plans[Math.floor(runs / 2)];
  if (!middle) throw new Error("there has to be a run");
  return middle;
}
