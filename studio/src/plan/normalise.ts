import type { Line, Place, PlanDocument } from "./types.ts";

/** A plan from the command line begins with EXPLAIN. Without it the query is the one that somebody wrote. */
export function withoutExplain(document: PlanDocument): PlanDocument {
  const before = /^\s*explain\s*(?:\([^)]*\)|analyze\b)?\s*/i.exec(document.query)?.[0] ?? "";
  if (before === "") return document;
  const lines = before.split("\n").length - 1;
  const place = ({ begin, end, line }: Place): Place => ({
    begin: Math.max(0, begin - before.length),
    end: Math.max(0, end - before.length),
    line: Math.max(1, line - lines),
  });
  return { ...withPlaces(document, place), query: document.query.slice(before.length) };
}

/** The same plan with all of its lines among the first ones of the query, whatever a file says about them. */
export function withinLines(document: PlanDocument, lines: number): PlanDocument {
  return withPlaces(document, (place) => ({ ...place, line: Math.min(Math.max(1, Math.floor(place.line) || 1), lines) }));
}

function withPlaces(document: PlanDocument, place: (place: Place) => Place): PlanDocument {
  const placed = <T extends { places: Place[] }>(one: T): T => ({ ...one, places: one.places.map(place) });
  const list = (all: Line[] | null) => all?.map(placed) ?? null;
  const { decisions } = document;
  return {
    ...document,
    syntax: document.syntax.map((node) => ({ ...node, where: place(node.where) })),
    steps: document.steps.map(placed),
    decisions: {
      ...decisions,
      written: decisions.written.map(placed),
      rules: decisions.rules.map((rule) => ({
        ...rule,
        changes: rule.changes.map((change) => ({ ...change, where: change.where && place(change.where) })),
        before: list(rule.before),
        after: list(rule.after),
      })),
    },
  };
}
