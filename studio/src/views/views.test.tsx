import { act } from "react";
import { createRoot, type Root } from "react-dom/client";
import { afterEach, beforeEach, expect, test, vi } from "vitest";
import { TextsContext } from "../i18n/context.tsx";
import { createTexts, type Language } from "../i18n/index.ts";
import { samples } from "../samples.ts";
import { StudioContext } from "../state/context.tsx";
import { createStudio, type Studio } from "../state/studio.ts";
import { FakeEngine } from "../testing/fake-engine.ts";
import workers from "../testing/documents/file-8-workers.json" with { type: "json" };
import type { PlanDocument } from "../plan/types.ts";
import { CsvView } from "./Csv.tsx";
import { ErrorsView } from "./Errors.tsx";
import { MarksView } from "./Marks.tsx";
import { StagesView } from "./Stages.tsx";
import { TimelineView } from "./Timeline.tsx";
import { WhyView } from "./Why.tsx";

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

beforeEach(async () => {
  place = document.body.appendChild(document.createElement("div"));
  root = createRoot(place);
  studio = createStudio({
    engine: new FakeEngine({ latency: 0 }),
    samples,
    readPlan: () => Promise.resolve({ ok: true, value: workers as unknown as PlanDocument }),
    loadExample: () => Promise.resolve("{}"),
  });
  await studio.start();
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
