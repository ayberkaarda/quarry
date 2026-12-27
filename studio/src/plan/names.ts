import type { Joins, PlanDocument } from "./types.ts";

/** The tables for the names in the orders of one group of joins, if each table is there only once. */
export function tableNames({ relations }: Joins): Map<string, string> {
  const once = (table: string) => relations.filter((one) => one.table === table).length === 1;
  return new Map(relations.flatMap(({ name, table }) => (table !== null && once(table) ? [[name, table]] : [])));
}

/** The group of joins that an order belongs to, if there is only one that it can be. */
export function groupOf(plan: PlanDocument, order: string): Joins | null {
  const groups = plan.decisions.joins.filter((joins) => joins.orders.some((one) => one.order === order));
  return groups.length === 1 ? (groups[0] ?? null) : null;
}

/** An order such as "((p t) s)" with the names of the tables. */
export function renameTables(order: string, names: Map<string, string>): string {
  const written = order.replaceAll(/[^\s()⋈]+/g, (name) => names.get(name) ?? name);
  // The parentheses around everything say nothing.
  return written.startsWith("(") && written.endsWith(")") ? written.slice(1, -1) : written;
}
