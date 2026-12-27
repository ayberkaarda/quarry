// Opens plans that the command line has written. A file can come from anybody, so nothing in it is trusted:
// the page gets a document only if all of it is as schema/plan.schema.json says and fits together.
import planSchema from "../../../schema/plan.schema.json";
import type { Line, PlanDocument } from "../plan/types.ts";
import type { Answer, EngineError, ReadPlanDocument } from "./api.ts";
import { countInUtf16 } from "./positions.ts";
import { findMismatch, type Schema } from "./schema.ts";

/** The largest plan of the 22 queries of TPC-H has 200 KB. */
export const largestDocument = 16 * 1024 * 1024;
/** Nobody can look at more of these, and drawing them would stop the page. The engine makes them for no usual query. */
export const mostSteps = 2_000;
export const mostNodes = 20_000;
export const mostLines = 10_000;
/** The engine reads no longer queries. */
const longestQuery = 1024 * 1024;
/** So much does it write down of the workers. */
const mostPipelines = 256;
const mostSlices = 128;

const schema: Schema = planSchema;
export const documentVersion = planSchema.properties.version.const;

const wrong = (code: "file" | "damaged", message: string, hint: string | null = null): { ok: false; error: EngineError } => ({
  ok: false,
  error: { code, message, hint, where: null, replacement: null, memory: null },
});

/** PowerShell writes UTF-16 when it sends what a program writes to a file. */
function decode(bytes: Uint8Array): string {
  const encoding = bytes[0] === 0xff && bytes[1] === 0xfe ? "utf-16le" : "utf-8";
  return new TextDecoder(encoding, { fatal: true }).decode(bytes);
}

type Tree = [name: string, lines: readonly { depth: number }[]];
const treesOf = ({ syntax, steps, decisions }: PlanDocument): Tree[] => {
  return [
    ["syntax", syntax],
    ["steps", steps],
    ["decisions.written", decisions.written],
    ...decisions.rules.flatMap((rule): [string, readonly Line[]][] => [
      [`before of ${rule.name}`, rule.before ?? []],
      [`after of ${rule.name}`, rule.after ?? []],
    ]),
  ];
};

const more = (count: number, what: string) => `more than ${count.toLocaleString("en")} ${what}`;

/** What is right but too much for the page, such as a list of 25,000 numbers in the query. */
function findTooMuch(document: PlanDocument): string | null {
  const { query, steps, syntax } = document;
  if (steps.length > mostSteps) return more(mostSteps, "steps");
  if (syntax.length > mostNodes) return more(mostNodes, "parts in the syntax tree");
  if (treesOf(document).some(([, lines]) => lines !== syntax && lines.length > mostSteps))
    return more(mostSteps, "steps before or after a rule");
  if (query.split("\n", mostLines + 1).length > mostLines) return more(mostLines, "lines in the query");
  if (query.length > longestQuery) return more(longestQuery, "characters in the query");
  return null;
}

/** Finds places that are outside of the query, or on another line than they say. */
function findWrongPlace(document: PlanDocument): string | null {
  const bytes = new TextEncoder().encode(document.query);
  const breaks: number[] = [];
  bytes.forEach((byte, index) => {
    if (byte === 10) breaks.push(index);
  });
  const lineOf = (at: number): number => {
    let [low, high] = [0, breaks.length];
    while (low < high) {
      const middle = (low + high) >> 1;
      if ((breaks[middle] ?? 0) < at) low = middle + 1;
      else high = middle;
    }
    return low + 1;
  };
  let wrong: string | null = null;
  const visit = (value: unknown): void => {
    if (wrong !== null || typeof value !== "object" || value === null) return;
    if ("begin" in value && "end" in value && "line" in value) {
      const { begin, end, line } = value as { begin: number; end: number; line: number };
      const place = `a place from ${String(begin)} to ${String(end)}`;
      if (begin > end || end > bytes.length) wrong = `${place} is outside of the query`;
      else if (line !== lineOf(begin)) wrong = `${place} is not on line ${String(line)}`;
      return;
    }
    Object.values(value).forEach(visit);
  };
  visit(document);
  return wrong;
}

/** Numbers of what was measured belong to the steps, and the page draws workers, times and parts. */
function findWrongMeasurement({ steps, measured }: PlanDocument): string | null {
  for (const { id, actual, qError } of steps) {
    const name = `steps[${String(id)}]`;
    if ((actual === null) !== (measured === null) || (qError === null) !== (measured === null))
      return `${name} was measured and the query not, or the other way round`;
    if (!actual || !measured) continue;
    const inputs = steps.filter(({ parent }) => parent === id).map((step) => step.actual?.rows);
    if (actual.inputRows.length !== inputs.length || actual.inputRows.some((rows, index) => rows !== inputs[index]))
      return `${name} has other input rows than its inputs gave`;
    if (actual.workers > measured.threads) return `${name} has more workers than there are threads`;
    const { memory } = actual;
    if (memory && (memory.spilledPartitions > memory.partitions || (memory.spilledBytes > 0 && memory.partitions === 0)))
      return `${name} has more parts in files than parts`;
  }
  if (!measured) return null;
  if (measured.pipelines.length > mostPipelines) return `there are more than ${String(mostPipelines)} pipelines`;
  for (const [index, pipeline] of measured.pipelines.entries()) {
    const { workers, morsels, begin, end, slices } = pipeline;
    const good =
      pipeline.steps.every((step) => step < steps.length) &&
      begin <= end &&
      end <= measured.milliseconds &&
      workers <= measured.threads &&
      slices.length <= workers * mostSlices &&
      slices.every(
        (slice) =>
          slice.worker < workers &&
          slice.firstMorsel + slice.morsels <= morsels &&
          begin <= slice.begin &&
          slice.begin <= slice.end &&
          slice.end <= end,
      );
    if (!good) return `measured.pipelines[${String(index)}] does not fit the steps, the threads or the time`;
  }
  return null;
}

/** The first thing that the schema cannot say, or null. */
function findContradiction(document: PlanDocument): string | null {
  const { steps } = document;
  if (steps.length === 0) return "there is no step";

  const isTree = (lines: readonly { depth: number }[]) =>
    lines.every((line, index) => {
      const before = lines[index - 1];
      return before ? line.depth >= 1 && line.depth <= before.depth + 1 : line.depth === 0;
    });
  for (const [name, lines] of treesOf(document)) {
    if (!isTree(lines)) return `${name}: the depths make no tree`;
  }
  for (const [index, step] of steps.entries()) {
    const parent = step.parent === null ? undefined : steps[step.parent];
    const fits = index === 0 ? step.parent === null : parent && parent.id < index && parent.depth === step.depth - 1;
    if (step.id !== index || !fits) return `steps[${String(index)}] has a wrong number or parent`;
  }
  return findWrongMeasurement(document) ?? findWrongPlace(document);
}

export const readPlanDocument: ReadPlanDocument = async (source) => {
  const tooLarge = wrong("file", `the file is larger than ${String(largestDocument / 1024 / 1024)} MB`);
  const howTo = "write one with quarry -c \"EXPLAIN (ANALYZE, FORMAT JSON) SELECT ...\" > plan.json";
  let text: string;
  if (typeof source === "string") {
    if (source.length > largestDocument) return tooLarge;
    text = source;
  } else {
    if (source.size > largestDocument) return tooLarge;
    let bytes: Uint8Array;
    try {
      bytes = new Uint8Array(await source.arrayBuffer());
    } catch {
      return wrong("file", "the file cannot be read", "it may have been moved or changed; choose it again");
    }
    try {
      text = decode(bytes);
    } catch {
      return wrong("damaged", "the file is no text", howTo);
    }
  }
  return parsePlanDocument(text, howTo);
};

function parsePlanDocument(text: string, howTo: string): Answer<PlanDocument> {
  let value: unknown;
  try {
    value = JSON.parse(text);
  } catch {
    return wrong("damaged", "the file is no JSON", howTo);
  }
  if (typeof value !== "object" || value === null || !("version" in value) || !("query" in value))
    return wrong("damaged", "the file has no plan", howTo);
  if (typeof value.version === "number" && value.version !== documentVersion) {
    const version = `the plan has version ${String(value.version)}, and this page reads version ${String(documentVersion)}`;
    return wrong("damaged", version, "use the engine and the page of the same release");
  }
  const mismatch = findMismatch(value, schema);
  if (mismatch !== null) return wrong("damaged", `the plan is wrong: ${mismatch}`);
  const document = value as PlanDocument;
  const tooMuch = findTooMuch(document);
  if (tooMuch !== null)
    return wrong("file", `the plan is too large to be shown: it has ${tooMuch}`, "the command line shows it with EXPLAIN");
  const contradiction = findContradiction(document);
  if (contradiction !== null) return wrong("damaged", `the plan is wrong: ${contradiction}`);
  countInUtf16(document, document.query);
  return { ok: true, value: document };
}
