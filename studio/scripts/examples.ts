// Writes the plans in public/examples with the command line that `just engine` has built.
import { writeFileSync } from "node:fs";
import { join } from "node:path";
import { firstSample, samples } from "../src/samples.ts";
import { middleOf, withSample } from "./native.ts";

const sql = samples.find((sample) => sample.id === firstSample)?.sql ?? "";
const runs = 15;

withSample((plan) => {
  const write = (name: string, ...options: string[]) => {
    const middle = middleOf(runs, () => plan(sql, ...options));
    writeFileSync(join(import.meta.dirname, "../public/examples", name), `${JSON.stringify(middle)}\n`);
    console.log(name, middle.measured?.milliseconds);
  };
  write("instruments-8-workers.json", "--threads", "8");
  write("instruments-small-memory.json", "--threads", "1", "--memory", "1MB");
});
