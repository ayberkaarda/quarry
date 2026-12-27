// Made from schema/plan.schema.json by scripts/plan_types.py. Change the schema and not this file.

export const PLAN_VERSION = 4;

/** The plan of a query, every decision of the optimiser, and what was measured if the query ran. */
export interface PlanDocument {
  /** Changes if an older reader could not use the document any more. */
  version: 4;
  /** The text of the query. */
  query: string;
  settings: Settings;
  /** The query as the parser has read it. The parts of a node follow it. */
  syntax: SyntaxNode[];
  /** The plan that runs. The inputs of a step follow it. */
  steps: Step[];
  decisions: Decisions;
  /** Only if the query has run. */
  measured: Measured | null;
}

/** The rules in the order in which they run. */
export type RuleName = "fold-constants" | "common-conditions" | "move-conditions" | "prune-columns" | "join-order" | "top-rows";

/** What an estimate relies on, from the best source to the worst one. With several sources it is the worst. */
export type Basis = "counted" | "common values" | "histogram" | "distinct values" | "sample" | "spread" | "guess";

/** How the order of the joins was found. */
export type Algorithm = "dynamic programming" | "greedy search" | "as written" | "forced";

/** One part of the query before any name is looked up. */
export interface SyntaxNode {
  /** What it is, such as "select", "join", "operator" or "column". */
  kind: string;
  /** What tells it from others of its kind, such as a name, an operator or a value. Long ones are cut. */
  text: string;
  /** How far the node is below the first one, which has 0. Its parts follow it. */
  depth: number;
  where: Place;
}

/** One step of a plan as EXPLAIN shows it. */
export interface Line {
  /** The kind of the step, such as "inner join". */
  operation: string;
  /** The step with its columns and conditions. */
  text: string;
  /** How far the step is below the last one, which has 0. The inputs of a step follow it. */
  depth: number;
  /** The parts of the query that the step comes from, from the first to the last. Empty if a rule made it. */
  places: Place[];
}

/** The estimate for one condition. */
export interface Condition {
  /** The condition as SQL. */
  condition: string;
  /** The part of the rows, or of the pairs of rows, that is left. */
  share: number;
  basis: Basis;
}

/** What the optimiser expects of a step. */
export interface Estimate {
  /** Rows of the result. */
  rows: number;
  /** The predicted time of the step alone. */
  milliseconds: number;
  basis: Basis;
  /** The conditions of the step. */
  conditions: Condition[];
}

/** What a scan took from a file. */
export interface FileRead {
  /** Row groups that were read. */
  groupsRead: number;
  /** Row groups in which no row can pass the conditions. */
  groupsSkipped: number;
  /** Segments that were read. */
  segmentsRead: number;
  /** Segments of the skipped row groups. */
  segmentsSkipped: number;
  /** Bytes that were read. */
  bytesRead: number;
}

/** What a step has kept. */
export interface Memory {
  /** The most memory at one time. */
  peakBytes: number;
  /** What went to files, because the memory had a limit. */
  spilledBytes: number;
  /** The parts of a join or an aggregate, or the sorted runs of a sort. */
  partitions: number;
  /** How many of them went to files. */
  spilledPartitions: number;
}

/** How far a step came. "complete": it gave all of its rows, but for those that `leftOut` counts. "stopped": a LIMIT above it had enough rows before it was at its end, so it may have more. "not run": a LIMIT above it had enough rows before it began. Nothing but a LIMIT ends a step early. */
export type Ending = "complete" | "stopped" | "not run";

/** What a step did. */
export interface Actual {
  /** Rows of the result. */
  rows: number;
  ending: Ending;
  /** Rows that a LIMIT or an OFFSET above has taken away before they came to this step, so that nothing was computed for them. Only for projections and UNION ALL. The estimate is about `rows` and these together. */
  leftOut: number;
  /** Rows of each input. */
  inputRows: number[];
  /** Chunks of the result. */
  chunks: number;
  /** The time of the step alone. The times of all workers are added, so it can be more than the time of the query. */
  milliseconds: number;
  /** The most workers that took part in the step at the same time. */
  workers: number;
  /** Only for joins, aggregates and sorts. */
  memory: Memory | null;
  /** Only for a scan of a table in a file. */
  file: FileRead | null;
}

/** The table that a scan reads. */
export interface ScannedTable {
  /** The name of the table. */
  name: string;
  /** Its name in the part of the query that reads it. Another part can use the same one for another table. */
  alias: string;
}

/** Which rows a step lets through: `rows` of them after the first `offset` ones. */
export interface RowLimit {
  /** The most rows. Nothing if there is only an OFFSET. */
  rows: number | null;
  /** How many rows are left out at the beginning. */
  offset: number;
}

/** Which input of a join a step is. The rows of the right one are all read first, into the hash table. Then the rows of the left one look for their partners. A left, single, semi, anti or mark join is about the rows of the left one. */
export type Side = "left" | "right";

/** One step of the plan that runs. */
export interface Step {
  /** The position in the list. */
  id: number;
  /** The step that takes the rows of this one. Nothing for the first step. */
  parent: number | null;
  /** How far the step is below the first one. */
  depth: number;
  /** The kind of the step, such as "inner join". */
  operation: string;
  /** The step with its columns and conditions. */
  text: string;
  /** Only for the inputs of a join. */
  side: Side | null;
  /** Only for a scan. */
  table: ScannedTable | null;
  /** Only for a LIMIT, and for a sort that keeps no more than the first rows. */
  limit: RowLimit | null;
  /** The parts of the query that the step comes from, from the first to the last. Empty if a rule made it. */
  places: Place[];
  estimate: Estimate;
  /** Only if the query has run. */
  actual: Actual | null;
  /** How far the estimated rows are from `rows` and `leftOut` together, as a factor. */
  qError: number | null;
}

/** A part of the text of the query. */
export interface Place {
  /** The first byte. */
  begin: number;
  /** The byte after the last one. */
  end: number;
  /** The line of the first byte, beginning with 1. */
  line: number;
}

/** One thing that a rule changed. */
export interface Change {
  /** What changed. */
  text: string;
  /** The part of the query, if there is one. */
  where: Place | null;
}

/** What a rule did. */
export interface Rule {
  name: RuleName;
  /** The name for a heading. */
  title: string;
  /** What the rule does and why. */
  description: string;
  /** Whether the rule was on. */
  enabled: boolean;
  /** The time that the rule took. */
  milliseconds: number;
  /** Empty if the plan is the same as before, and only then. */
  changes: Change[];
  /** The plan before the rule, if it changed something. */
  before: Line[] | null;
  /** The plan after the rule, if it changed something. */
  after: Line[] | null;
}

/** One of the inputs whose joins are put in order. */
export interface Relation {
  /** The name in the orders. */
  name: string;
  /** The table, if the relation reads only one. `name` stands for it in these orders, and only here: other joins of the query can use the same name for another table. */
  table: string | null;
  /** The step that gives the rows. */
  step: string;
  /** Rows before the conditions. */
  tableRows: number;
  /** Rows that are expected. */
  rows: number;
  /** Whether it is the right side of an outer, semi, anti, single or mark join. */
  dependent: boolean;
  /** Relations that have to be joined before it. */
  needs: string[];
}

/** One order of the joins. */
export interface Order {
  /** The order with parentheses. The hash table is built from the right side of each join. */
  order: string;
  /** The predicted time of the joins alone. */
  milliseconds: number;
  /** Rows of the largest result between two joins. */
  mostRows: number;
  /** Whether the plan has this order. */
  chosen: boolean;
  /** Whether it is the order of the query. */
  written: boolean;
  /** Why it was chosen, or why it was not. */
  reason: string;
}

/** Joins that were put in order together. */
export interface Joins {
  /** What is joined. */
  relations: Relation[];
  /** The conditions between them. */
  conditions: Condition[];
  algorithm: Algorithm;
  /** Whether all orders that are possible were compared. With more than 12 relations a greedy search builds one order, and only that one and the order of the query are compared. */
  exhaustive: boolean;
  /** How many orders were compared. */
  considered: number;
  /** The chosen order first, then the cheapest others, and the order of the query. */
  orders: Order[];
  /** Why the joins could not be put in any order. */
  note: string | null;
}

/** Everything that the optimiser decided. */
export interface Decisions {
  /** The time of the optimiser, without the time to write this down. */
  milliseconds: number;
  /** The plan before all rules. */
  written: Line[];
  /** All rules in the order in which they run. */
  rules: Rule[];
  /** Empty if the query has no joins or the rule is off. */
  joins: Joins[];
}

/** What was asked for. */
export interface Settings {
  /** Rules that were off. */
  disabledRules: RuleName[];
  /** What the optimiser knew about the tables: the real statistics, none, or wrong ones for tests. */
  statistics: "real" | "none" | "wrong";
  /** Orders of joins that were asked for. */
  joinOrders: string[];
}

/** Morsels that a worker did one after the other. */
export interface Slice {
  /** The number of the worker in the pipeline. */
  worker: number;
  /** Counted from 0 in the pipeline. */
  firstMorsel: number;
  /** Other workers may have done some in between. */
  morsels: number;
  /** In milliseconds since the query began. */
  begin: number;
  /** In milliseconds since the query began. */
  end: number;
}

/** Steps that ran at the same time. Every worker pushed its morsels through all of them. */
export interface Pipeline {
  /** The numbers of the steps, in the order in which the rows went through them. */
  steps: number[];
  /** The parts into which its input was cut. */
  morsels: number;
  /** Threads that took them. */
  workers: number;
  /** In milliseconds since the query began. */
  begin: number;
  /** In milliseconds since the query began. */
  end: number;
  /** When each worker was busy. Neighbours are put together if there are many. */
  slices: Slice[];
}

/** Measurements of the whole query. */
export interface Measured {
  /** The time from the first row to the last one. */
  milliseconds: number;
  /** The most threads that a statement may use. */
  threads: number;
  /** The memory in bytes that joins, aggregates and sorts may use together. Nothing if there was no limit. */
  memoryLimit: number | null;
  /** In the order in which they were at an end, but not more than 256. */
  pipelines: Pipeline[];
}
