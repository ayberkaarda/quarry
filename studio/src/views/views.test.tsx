import { act } from "react";
import { createRoot, type Root } from "react-dom/client";
import { afterEach, beforeEach, expect, test, vi } from "vitest";
import { TextsContext } from "../i18n/context.tsx";
import { createTexts, type Language } from "../i18n/index.ts";
import { samples } from "../samples.ts";
import { StudioContext } from "../state/context.tsx";
import { createStudio, type Studio } from "../state/studio.ts";
import { badRows, documents, FakeEngine, notRun, stepDocuments, type FakeOptions } from "../testing/fake-engine.ts";
import workers from "../testing/documents/file-8-workers.json" with { type: "json" };
import spill from "../testing/documents/file-spill.json" with { type: "json" };
import { withoutExplain } from "../plan/normalise.ts";
import { joinsOf, layoutLanes } from "../plan/layout.ts";
import { createModel } from "../plan/model.ts";
import { PlanCanvas } from "../plan/PlanCanvas.tsx";
import type { PlanDocument } from "../plan/types.ts";
import { Guard } from "./Broken.tsx";
import { CsvView } from "./Csv.tsx";
import { ErrorsView } from "./Errors.tsx";
import { MarksView } from "./Marks.tsx";
import { Spill, spilledBlock } from "./Spill.tsx";
import { mostLines, StagesView } from "./Stages.tsx";
import { StudioView, TimeByStep } from "./Studio.tsx";
import { mostLanes, TimelineView } from "./Timeline.tsx";
import { tip, WhyView } from "./Why.tsx";

// The whole page with the editor and the real engine is tested in a browser.
Object.assign(globalThis, { IS_REACT_ACT_ENVIRONMENT: true });
const nothing = () => undefined;
vi.stubGlobal("ResizeObserver", class {
  observe = nothing;
  disconnect = nothing;
});
vi.stubGlobal("matchMedia", () => ({ matches: true, addEventListener: nothing, removeEventListener: nothing }));

let root: Root;
let place: HTMLElement;
let studio: Studio;
/** What the next file has in it. */
let inFile: PlanDocument;
const native = workers as unknown as PlanDocument;

async function begin(options: FakeOptions = {}): Promise<void> {
  studio = createStudio({
    engine: new FakeEngine({ latency: 0, ...options }),
    samples,
    readPlan: () => Promise.resolve({ ok: true, value: inFile }),
    loadExample: () => Promise.resolve("{}"),
  });
  await studio.start();
}

beforeEach(async () => {
  place = document.body.appendChild(document.createElement("div"));
  root = createRoot(place);
  inFile = native;
  await begin();
});
afterEach(() => {
  act(() => {
    root.unmount();
  });
  place.remove();
});

async function show(View: () => React.ReactNode, language: Language = "en"): Promise<void> {
  await act(async () => {
    root.render(
      <StudioContext value={studio}>
        <TextsContext value={createTexts(language)}>
          <View />
        </TextsContext>
      </StudioContext>,
    );
    await Promise.resolve();
  });
}
const text = () => place.textContent.replaceAll("\u00a0", " ");
const press = async (name: RegExp) => {
  const button = [...place.querySelectorAll("button")].find((one) => name.test(one.textContent));
  if (!button) throw new Error(`there is no button ${String(name)}`);
  await act(async () => {
    button.click();
    await new Promise((done) => setTimeout(done, 20));
  });
};

test("before a run there is nothing to explain, and the page says what to do", async () => {
  for (const View of [WhyView, StagesView, TimelineView]) {
    await show(View);
    expect(place.querySelectorAll("h1")).toHaveLength(1);
    expect(place.querySelector("a, button")).not.toBeNull();
  }
});

test("another order of the joins is forced and compared", async () => {
  await studio.run();
  await show(WhyView);
  expect(text()).toContain("Chosen");
  await press(/^Force$/);
  expect(place.querySelector("h1")?.textContent).toMatch(/on paper, .* on the clock$/);
  expect(place.querySelectorAll("[data-plan]")).toHaveLength(2);
});

test("what two plans have in common is said once", () => {
  const texts = createTexts("en");
  const chosen = createModel(documents.main);
  const [first, second] = joinsOf(chosen).filter((block) => block.kind === "join").reverse();
  const steps = documents.main.steps.map((step) =>
    step.id === second?.core.id && step.actual ? { ...step, actual: { ...step.actual, rows: 5 } } : step,
  );
  expect(tip(chosen, createModel({ ...documents.main, steps }), texts)).toContain(
    `Both plans begin with “Join tracks”. Then “Join stations” leaves ${texts.count(second?.came ?? 0)} rows in the chosen plan, and “Join stations” leaves 5 in the forced one.`,
  );
  const other = steps.map((step) => (step.id === first?.core.id && step.actual ? { ...step, actual: { ...step.actual, rows: 6 } } : step));
  expect(tip(chosen, createModel({ ...documents.main, steps: other }), texts)).not.toContain("Both");
});

test("each rule can be looked at", async () => {
  await studio.run();
  await show(StagesView);
  expect(place.querySelector("h1")?.textContent).toBe("Lines 11, 12 and 13 move into the scans");
  await press(/^Join order$/);
  expect(place.querySelector("h1")?.textContent).toMatch(/line/i);
});

test("a trace with eight workers has a line for each of them", async () => {
  await studio.run();
  await studio.openExample({ file: "workers" });
  await show(TimelineView);
  expect(place.querySelector("h1")?.textContent).toMatch(/^Eight workers need/);
  for (let worker = 1; worker <= 8; worker += 1) expect(text()).toContain(`Worker ${worker}`);
});

test("a step that a limit has kept from running shows no time and says so, in a plan with parts too", async () => {
  const model = createModel(stepDocuments["limit, union"]);
  const layout = layoutLanes(model, { level: 2, width: 996, height: 738, folded: new Set() });
  await show(() => <PlanCanvas model={model} layout={layout} detail={2} label="plan" />);
  const label = (name: string) =>
    [...place.querySelectorAll("[role=listitem] + div")].find((one) => one.textContent.startsWith(name))?.textContent;
  expect(label("Scan tracks")).toMatch(/^Scan tracks30,000 → 0not run$/);
  expect(label("Union")).toBe("Union40 rows");
});

test("no time gets no bar", async () => {
  const steps = documents.large.steps.map((step) => (step.actual ? { ...step, actual: { ...step.actual, milliseconds: 0 } } : step));
  const model = createModel({ ...documents.large, steps });
  await show(() => <TimeByStep model={model} selected={model.root} onSelect={nothing} />);
  const bars = [...place.querySelectorAll<HTMLElement>("[aria-pressed] [aria-hidden]")];
  expect(bars.length).toBeGreaterThan(2);
  for (const bar of bars) expect(bar.style.width).toBe("0%");
});

test("a file with more workers than can be seen shows the first ones and says so", async () => {
  inFile = { ...native, measured: native.measured && { ...native.measured, threads: 1024 } };
  await studio.openFile(new File(["x"], "many.json"));
  await show(TimelineView);
  expect(text()).toContain(`Worker ${mostLanes}`);
  expect(text()).not.toContain(`Worker ${mostLanes + 1}`);
  expect(text()).toContain(`Only ${mostLanes} of 1,024 workers are shown.`);
});

test("a plan that has not run says nothing about threads, and the run of this tab stays", async () => {
  await studio.run();
  inFile = notRun(native);
  await studio.openFile(new File(["x"], "plan.json"));
  await show(TimelineView);
  expect(place.querySelector("h1")?.textContent).toMatch(/^One thread works for/);
  expect(place.querySelectorAll("tbody tr").length).toBeGreaterThan(3);
});

test("places far behind the end of a query, and a very long query, are drawn within limits", async () => {
  const far = 200_000_000;
  inFile = {
    ...documents.main,
    syntax: documents.main.syntax.map((node) => ({ ...node, where: { ...node.where, line: far } })),
    steps: documents.main.steps.map((step) => ({ ...step, places: step.places.map((one) => ({ ...one, line: far })) })),
  };
  await studio.openFile(new File(["x"], "far.json"));
  await show(StagesView);
  expect(place.querySelector("h1")).not.toBeNull();
  const lines = mostLines + 500;
  inFile = { ...documents.main, query: Array.from({ length: lines }, () => "-- x").join("\n") };
  await studio.openFile(new File(["x"], "long.json"));
  await show(StagesView);
  expect(text()).toContain("Only the first 2,000 of 2,500 lines are shown.");
  expect(place.querySelectorAll("div[title='-- x']")).toHaveLength(mostLines);
});

test("a view that cannot be drawn leaves the tables, the query and the other views alone", async () => {
  const quiet = vi.spyOn(console, "error").mockImplementation(nothing);
  await studio.csv.open(new File(["x"], "good.csv"));
  await studio.csv.load();
  await studio.openFile(new File(["x"], "bad.json"));
  const mistake = { is: true };
  const View = () => {
    if (mistake.is) throw new RangeError("Invalid array length");
    return <h1>drawn</h1>;
  };
  const { file } = studio.getState();
  const Guarded = () => (
    <Guard about={[file]}>
      <View />
    </Guard>
  );
  await show(Guarded);
  expect(place.querySelector("h1")?.textContent).toBe("This view cannot be drawn");
  expect(text()).toContain("Invalid array length");
  expect(studio.getState().tables).toHaveLength(5);
  mistake.is = false;
  await press(/^Try again$/);
  expect(place.querySelector("h1")?.textContent).toBe("drawn");
  mistake.is = true;
  await show(() => <Guarded />);
  await press(/^Close the file$/);
  expect(studio.getState()).toMatchObject({ file: null });
  expect(studio.getState().tables).toHaveLength(5);
  quiet.mockRestore();
});

/** The first run gives 50 ms, and the other order the time of `other`. */
async function forced(other: number, language: Language = "en"): Promise<void> {
  await begin({ times: [50, 50, 50, 50, 50, other, other, other, other, other] });
  await studio.run();
  await show(WhyView, language);
  await press(language === "en" ? /^Force$/ : /^Dayat$/);
}

test("the times of two orders are compared in the right direction", async () => {
  const [best, ...others] = documents.main.decisions.joins[0]?.orders ?? [];
  const cost = createTexts("en").time((others[0]?.milliseconds ?? 0) - (best?.milliseconds ?? 0)).replace("\u00a0", " ");
  await forced(30);
  expect(text()).toContain(`Chosen by ${cost} on paper, slower by 20.00 ms on the clock`);
  await forced(80);
  expect(text()).toContain(`Chosen by ${cost} on paper, faster by 30.00 ms on the clock`);
  await forced(50.5);
  expect(text()).toContain(`Chosen by ${cost} on paper, equal on the clock`);
  await forced(80, "tr");
  expect(text()).toContain("saatte de 30,00 ms önde");
});

test("only a search that has compared all orders says that it found the cheapest one", async () => {
  await studio.run();
  await show(WhyView);
  expect(text()).toMatch(/The cheapest of \d+ join orders was chosen/);
  const { decisions } = documents.main;
  const joins = decisions.joins.map((one) => ({
    ...one,
    exhaustive: false,
    algorithm: "greedy search" as const,
    considered: 2,
    orders: one.orders.filter((order) => order.chosen || order.written),
  }));
  await begin({ plan: { ...documents.main, decisions: { ...decisions, joins } } });
  await studio.run();
  await show(WhyView);
  expect(text()).toContain("There are too many join orders to compare all of them");
  expect(text()).toContain("Orders that were compared");
  expect(text()).not.toMatch(/cheapest of|All two/);
});

test("a greedy search that kept the written order does not say that it was the only one", async () => {
  const { decisions } = documents.main;
  const joins = decisions.joins.map((one) => ({
    ...one,
    exhaustive: false,
    algorithm: "greedy search" as const,
    considered: 1,
    orders: one.orders.filter((order) => order.chosen).map((order) => ({ ...order, written: true })),
  }));
  await begin({ plan: { ...documents.main, decisions: { ...decisions, joins } } });
  await studio.run();
  await show(WhyView);
  expect(place.querySelector("h1")?.textContent).toBe("There are too many join orders to compare all of them");
  expect(text()).not.toContain("only one order");
});

test.each(["en", "tr"] as const)("a query that was only explained has stages and orders, and no times, in %s", async (language) => {
  studio.edit(`EXPLAIN ${studio.getState().text}`);
  await studio.run();
  const { t } = createTexts(language);
  await show(StagesView, language);
  expect(text()).not.toContain(t("before.stages"));
  expect(text()).toContain("release_year = 2026");
  await show(WhyView, language);
  expect(text()).toContain(t("why.onlyExplained"));
  expect(text()).not.toContain("<0");
  expect(text()).not.toContain(t("why.median", { n: 5 }));
  const bars = [...place.querySelectorAll<HTMLElement>("tbody [aria-hidden]")].map((bar) => parseFloat(bar.style.width));
  expect(Math.max(...bars)).toBe(100);
  for (const button of place.querySelectorAll("tbody button")) expect(button.getAttribute("aria-disabled")).toBe("true");
  await show(TimelineView, language);
  expect(place.querySelectorAll("tbody tr")).toHaveLength(0);
});

test.each(["en", "tr"] as const)("numbers of any size stay short, in %s", async (language) => {
  // The engine really expects so many rows if many tables have no condition. The times are the largest that are read.
  const plan: PlanDocument = {
    ...documents.main,
    measured: documents.main.measured && { ...documents.main.measured, milliseconds: 1e10 },
    steps: documents.main.steps.map((step) => ({
      ...step,
      estimate: { ...step.estimate, rows: 1e100, milliseconds: 1e100 },
      actual: step.actual && { ...step.actual, milliseconds: 1e10 },
    })),
    decisions: {
      ...documents.main.decisions,
      joins: documents.main.decisions.joins.map((one) => ({
        ...one,
        orders: one.orders.map((order, index) => ({ ...order, milliseconds: 1e100 * (index + 1) })),
      })),
    },
  };
  await begin({ plan });
  await studio.run();
  const model = createModel(plan);
  const layout = layoutLanes(model, { level: 2, width: 996, height: 738, folded: new Set() });
  const canvas = () => <PlanCanvas model={model} layout={layout} detail={2} label="plan" />;
  for (const View of [StudioView, WhyView, StagesView, TimelineView, canvas]) {
    await show(View, language);
    const said: string[] = [...place.querySelectorAll("[aria-label]")].map((one) => one.getAttribute("aria-label") ?? "");
    const words = document.createTreeWalker(place, NodeFilter.SHOW_TEXT);
    while (words.nextNode()) said.push(words.currentNode.nodeValue ?? "");
    for (const one of said) expect(one).not.toMatch(/Infinity|NaN|∞|(\d[.,]?){18}/);
  }
});

test("the parts of a step that went to disk are counted", async () => {
  const plan = withoutExplain(spill as unknown as PlanDocument);
  const model = createModel(plan);
  const block = spilledBlock(model);
  const memory = block?.core.actual?.memory;
  if (!block || !memory) throw new Error("nothing went to disk");
  const said = async (spilledPartitions: number, partitions = 16) => {
    const actual = block.core.actual && { ...block.core.actual, memory: { ...memory, partitions, spilledPartitions } };
    const changed = { ...block, core: { ...block.core, actual } };
    await show(() => <Spill model={model} block={changed} onPlan={nothing} />);
    return { arrows: place.querySelectorAll("[role=img] svg").length, parts: place.querySelectorAll("[role=img] > div").length };
  };
  expect(await said(13)).toEqual({ arrows: 13, parts: 16 });
  expect(text()).toContain("13 of 16 parts went to disk");
  expect(text()).toContain("3 parts stayed in memory; 13 were written out");
  expect(await said(16)).toEqual({ arrows: 16, parts: 16 });
  expect(text()).toContain("All of them were written out");
  // A file can say that more parts were written than there are.
  expect(await said(40, 2)).toEqual({ arrows: 2, parts: 2 });
});

test("lines that were left out are not told as if a few of them were all", async () => {
  await studio.csv.open(new File(["x"], "bad.csv"));
  await studio.csv.load();
  await studio.csv.loadGood();
  await show(CsvView);
  expect(text()).toContain("Left out: lines 10,415, 16,426, 21,739 and 26,130.");
  const engine = new FakeEngine({ latency: 0 });
  const check = engine.checkCsv.bind(engine);
  engine.checkCsv = async () => {
    const answer = await check();
    const bad = Array.from({ length: 50 }, (_, index) => ({ ...badRows[0], line: index + 1 }) as (typeof badRows)[0]);
    return answer.ok ? { ...answer, value: { ...answer.value, badRows: 400, bad } } : answer;
  };
  const readPlan = () => Promise.resolve({ ok: true as const, value: inFile });
  studio = createStudio({ engine, samples, readPlan, loadExample: () => Promise.resolve(null) });
  await studio.start();
  await studio.csv.open(new File(["x"], "bad.csv"));
  await studio.csv.load();
  await show(CsvView);
  expect(text()).toContain("350 more are not shown.");
  await studio.csv.loadGood();
  await show(CsvView);
  expect(text()).toContain("Left out: lines 1, 2, 3, 4, 5, 6 and 394 more.");
});

test("columns that could not be measured are not measured for good", async () => {
  const engine = new FakeEngine({ latency: 0 });
  const storage = engine.storage.bind(engine);
  engine.storage = () =>
    Promise.resolve({
      ok: false,
      error: { code: "cancelled", message: "cancelled", hint: null, where: null, replacement: null, memory: null },
    });
  const readPlan = () => Promise.resolve({ ok: true as const, value: inFile });
  studio = createStudio({ engine, samples, readPlan, loadExample: () => Promise.resolve(null) });
  await studio.start();
  await studio.csv.open(new File(["x"], "good.csv"));
  await studio.csv.load();
  await show(CsvView);
  expect(text()).toContain("The columns were not measured.");
  expect(text()).not.toContain("Measuring the columns");
  engine.storage = storage;
  await press(/^Measure them$/);
  await show(CsvView);
  expect(text()).toContain("How each column is stored");
});

test("text from a file is text and no markup", async () => {
  await studio.csv.open(new File(["x"], "bad<b>.csv"));
  await show(CsvView);
  expect(place.querySelector("img, b b")).toBeNull();
  expect(text()).toContain("<img src=x onerror=alert(1)>");
  expect(place.querySelector("h1")?.textContent).toBe("bad<b>.csv");
});

test("no view has a text without a value in it, in both languages", async () => {
  await studio.run();
  for (const language of ["en", "tr"] as const) {
    for (const View of [WhyView, StagesView, TimelineView, CsvView, ErrorsView, MarksView]) {
      await show(View, language);
      expect(text()).not.toMatch(/\{\w+\}|undefined|NaN/);
    }
  }
});
