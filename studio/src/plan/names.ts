import { readScan } from "./model.ts";
import type { PlanDocument } from "./types.ts";

/** The names of the tables for the short names of the query, if each table is there only once. */
export function tableNames(plan: PlanDocument): Map<string, string> {
  const scans = plan.steps.filter((step) => step.operation === "scan").map((step) => readScan(step.text));
  const once = (table: string) => scans.filter((scan) => scan.table === table).length === 1;
  return new Map(scans.filter((scan) => once(scan.table)).map((scan) => [scan.alias, scan.table]));
}

/** An order such as "((p t) s)" with the names of the tables. */
export function renameTables(order: string, names: Map<string, string>): string {
  const written = order.replaceAll(/[^\s()⋈]+/g, (name) => names.get(name) ?? name);
  // The parentheses around everything say nothing.
  return written.startsWith("(") && written.endsWith(")") ? written.slice(1, -1) : written;
}
