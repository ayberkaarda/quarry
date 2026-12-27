// Writes the plans in public/examples with the command line that `just engine` has built.
import { execFileSync } from "node:child_process";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { PlanDocument } from "../src/plan/types.ts";
import { firstSample, samples } from "../src/samples.ts";

const root = join(import.meta.dirname, "../..");
const windows = process.platform === "win32";
const build = join(process.env["QUARRY_BUILD"] ?? join(root, "build"), windows ? "windows" : "linux");
const program = process.env["QUARRY"] ?? join(build, "cli", windows ? "quarry.exe" : "quarry");
const sql = samples.find((sample) => sample.id === firstSample)?.sql ?? "";
const runs = 15;

const folder = mkdtempSync(join(tmpdir(), "quarry-"));
const database = join(folder, "sample.qry");
const quarry = (...options: string[]) =>
  execFileSync(program, [database, ...options], { encoding: "utf8", maxBuffer: 1 << 28 });

/** The run in the middle of many, so that nothing that happened to a single one is shown. */
function example(name: string, ...options: string[]): void {
  const plans = Array.from({ length: runs }, () => quarry(...options, "-c", `EXPLAIN (ANALYZE, FORMAT JSON) ${sql}`));
  const time = (plan: string) => (JSON.parse(plan) as PlanDocument).measured?.milliseconds ?? 0;
  const sorted = plans.map((plan) => ({ plan, time: time(plan) })).sort((a, b) => a.time - b.time);
  const middle = sorted[Math.floor(runs / 2)];
  if (!middle) return;
  writeFileSync(join(root, "studio/public/examples", name), `${middle.plan.trim()}\n`);
  console.log(name, middle.time);
}

quarry("--sample", "-c", "SELECT 1;");
example("instruments-8-workers.json", "--threads", "8");
example("instruments-small-memory.json", "--threads", "1", "--memory", "1MB");
rmSync(folder, { recursive: true });
