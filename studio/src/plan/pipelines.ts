import { type Texts } from "../i18n/index.ts";
import { isJoin, type Model } from "./model.ts";
import type { Pipeline, Slice } from "./types.ts";
import { title } from "./words.ts";

/** A pipeline with the short ones that only finish its work, such as putting the parts of a hash table together. */
export interface Flow {
  id: number;
  name: string;
  /** What happens in it, from the first step to the last one. */
  steps: string[];
  workers: number;
  morsels: number;
  /** The time of all workers. */
  work: number;
  begin: number;
  end: number;
  slices: Slice[];
}

export function flowsOf(model: Model, texts: Texts): Flow[] {
  const flows: (Flow & { last: number })[] = [];
  const pipelines: Pipeline[] = model.document.measured?.pipelines ?? [];
  pipelines.forEach((pipeline, id) => {
    const [first] = pipeline.steps;
    const last = pipeline.steps.at(-1);
    if (first === undefined || last === undefined) return;
    const work = pipeline.slices.reduce((all, slice) => all + slice.end - slice.begin, 0);
    const before = flows.at(-1);
    if (pipeline.steps.length === 1 && before?.last === first) {
      before.work += work;
      before.end = Math.max(before.end, pipeline.end);
      before.workers = Math.max(before.workers, pipeline.workers);
      before.slices = [...before.slices, ...pipeline.slices];
      return;
    }
    flows.push({
      id,
      name: nameOf(model, first, texts),
      steps: stepsOf(model, pipeline.steps, texts),
      workers: pipeline.workers,
      morsels: pipeline.morsels,
      work,
      begin: pipeline.begin,
      end: pipeline.end,
      slices: pipeline.slices,
      last,
    });
  });
  return flows;
}

function nameOf(model: Model, step: number, texts: Texts): string {
  const block = model.byStep.get(step);
  if (!block) return "";
  return block.table ?? title(block, texts);
}

function stepsOf(model: Model, steps: readonly number[], texts: Texts): string[] {
  const { t } = texts;
  const names: string[] = [];
  steps.forEach((id, index) => {
    const step = model.document.steps[id];
    const block = model.byStep.get(id);
    if (!step || !block) return;
    let name: string;
    if (step.operation === "scan") name = t("flow.scan");
    else if (step.operation === "filter") name = t("flow.filter");
    else if (step.operation === "project" || (step.operation === "limit" && block.kind === "top")) return;
    else if (isJoin(step.operation) && comesFromRight(model, id, steps[index - 1])) name = t("flow.build");
    else if (index === 0 && steps.length > 1 && block.kind !== "scan") name = t("flow.read", { name: title(block, texts) });
    else name = title(block, texts).toLocaleLowerCase(texts.language);
    if (names.at(-1) !== name) names.push(name);
  });
  return names;
}

/** The right input of a join goes into the hash table. */
function comesFromRight(model: Model, join: number, before: number | undefined): boolean {
  const inputs = model.document.steps.filter((step) => step.parent === join);
  return before !== undefined && inputs.length > 1 && inputs[1]?.id === before;
}

/** Round numbers for an axis. */
export function ticks(end: number, most: number): number[] {
  if (end <= 0) return [0];
  const rough = end / most;
  const power = 10 ** Math.floor(Math.log10(rough));
  const step = [1, 2, 5, 10].map((times) => times * power).find((size) => size >= rough) ?? rough;
  return Array.from({ length: Math.floor(end / step + 1e-9) + 1 }, (_, index) => index * step);
}
