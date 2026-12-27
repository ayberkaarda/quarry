// Opens plans that the command line has written. A file can come from anybody, so nothing in it is trusted:
// the page gets a document only if all of it is as schema/plan.schema.json says and fits together.
import planSchema from "../../../schema/plan.schema.json";
import type { Line, PlanDocument } from "../plan/types.ts";
import type { Answer, EngineError, ReadPlanDocument } from "./api.ts";
import { countInUtf16 } from "./positions.ts";
import { findMismatch, type Schema } from "./schema.ts";

/** The largest plan of the 22 queries of TPC-H has 200 KB. */
export const largestDocument = 16 * 1024 * 1024;
/** Nobody can look at more, and drawing them would stop the page. */
export const mostSteps = 2_000;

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

/** The first thing that the schema cannot say, or null. */
function findContradiction(document: PlanDocument): string | null {
  const { steps, measured, decisions, syntax } = document;
  if (steps.length === 0) return "there is no step";
  if (steps.length > mostSteps) return `there are more than ${String(mostSteps)} steps`;

  const isTree = (lines: readonly { depth: number }[]) =>
    lines.every((line, index) => {
      const before = lines[index - 1];
      return before ? line.depth >= 1 && line.depth <= before.depth + 1 : line.depth === 0;
    });
  const trees: [string, readonly { depth: number }[]][] = [
    ["syntax", syntax],
    ["steps", steps],
    ["decisions.written", decisions.written],
    ...decisions.rules.flatMap((rule): [string, readonly Line[]][] => [
      [`before of ${rule.name}`, rule.before ?? []],
      [`after of ${rule.name}`, rule.after ?? []],
    ]),
  ];
  for (const [name, lines] of trees) {
    if (!isTree(lines)) return `${name}: the depths make no tree`;
    if (lines.length > 50 * mostSteps) return `${name} is too long`;
  }
  for (const [index, step] of steps.entries()) {
    const parent = step.parent === null ? undefined : steps[step.parent];
    const fits = index === 0 ? step.parent === null : parent && parent.id < index && parent.depth === step.depth - 1;
    if (step.id !== index || !fits) return `steps[${String(index)}] has a wrong number or parent`;
  }

  if (measured) {
    for (const [index, pipeline] of measured.pipelines.entries()) {
      const good =
        pipeline.steps.every((step) => step < steps.length) &&
        pipeline.begin <= pipeline.end &&
        pipeline.slices.every((slice) => slice.worker < measured.threads && slice.begin <= slice.end);
      if (!good) return `measured.pipelines[${String(index)}] does not fit the steps, the threads or the time`;
    }
  }

  const bytes = new TextEncoder().encode(document.query).length;
  let place: string | null = null;
  const visit = (value: unknown): void => {
    if (typeof value !== "object" || value === null) return;
    if ("begin" in value && "end" in value && "line" in value) {
      const { begin, end } = value as { begin: number; end: number };
      if (begin > end || end > bytes) place = `a place from ${String(begin)} to ${String(end)} is outside of the query`;
      return;
    }
    Object.values(value).forEach(visit);
  };
  visit(document);
  return place;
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
  const contradiction = findContradiction(document);
  if (contradiction !== null) return wrong("damaged", `the plan is wrong: ${contradiction}`);
  countInUtf16(document, document.query);
  return { ok: true, value: document };
}
