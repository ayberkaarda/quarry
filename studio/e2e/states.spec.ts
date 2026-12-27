// Every state of the design as a visitor gets there, in both languages and on two screens.
import { AxeBuilder } from "@axe-core/playwright";
import type { Language } from "../src/i18n/index.ts";
import { desktop, expect, phone, requests, sql, Studio, test } from "./page.ts";

interface State {
  /** What is done after the page is open. */
  reach?: (studio: Studio) => Promise<void>;
  /** The engine is not there, or it never comes. */
  engine?: "waits";
  title: (studio: Studio) => string | RegExp;
}

const numbers = /\d/;
const states: Record<string, State> = {
  Studio: { reach: (studio) => studio.run(), title: () => numbers },
  Why: {
    reach: async (studio) => {
      await studio.run();
      await studio.go("why");
      await studio.button("why.force").first().click();
      await expect(studio.page.locator("[data-plan]")).toHaveCount(2);
    },
    title: () => numbers,
  },
  Stages: {
    reach: async (studio) => {
      await studio.run();
      await studio.go("stages");
    },
    title: () => /11.*12.*13/,
  },
  Large: {
    reach: async (studio) => {
      await studio.choose("every-region");
      await studio.run();
      await expect(studio.page.locator("[data-viewport]")).toBeVisible();
    },
    title: () => numbers,
  },
  Timeline: {
    reach: async (studio) => {
      await studio.run();
      await studio.go("timeline");
      await studio.button("example.workers").click();
      await expect(studio.page.getByText(studio.t("timeline.worker", { n: 8 }), { exact: true })).toBeVisible();
    },
    title: () => numbers,
  },
  "Timeline-own": {
    reach: async (studio) => {
      await studio.run();
      await studio.go("timeline");
    },
    title: () => numbers,
  },
  Explain: {
    reach: async (studio) => {
      await studio.write(`EXPLAIN ${sql}`);
      await studio.run();
    },
    title: (studio) => studio.t("head.planned"),
  },
  "Script-failed": {
    reach: async (studio) => {
      await studio.write("CREATE TABLE kept AS SELECT 1 AS a;\nSELECT nme FROM stations");
      await studio.run();
    },
    title: () => /nme/,
  },
  Csv: {
    reach: (studio) => studio.csv("requests.csv", requests()),
    title: () => "requests.csv",
  },
  "Csv-Bad": {
    reach: async (studio) => {
      await studio.csv("requests.csv", requests(true));
      await studio.button("csv.load").click();
    },
    title: (studio) => studio.t("bad.title", { n: 4, all: 24_000 }),
  },
  "Csv-Done": {
    reach: async (studio) => {
      await studio.csv("requests.csv", requests(true));
      await studio.button("csv.load").click();
      await studio.button("bad.load", { good: 23_996, n: 4 }).click();
      await expect(studio.page.getByRole("heading", { name: studio.t("storage.title") })).toBeVisible();
    },
    title: () => /MB.*KB/,
  },
  Loading: { engine: "waits", title: (studio) => studio.t("loading.title") },
  Empty: { title: (studio) => studio.t("tables.title") },
  NoRows: {
    reach: async (studio) => {
      await studio.write(sql.replace("Coast", "Cost"));
      await studio.run();
    },
    title: () => /Cost/,
  },
  Running: {
    reach: async (studio) => {
      await studio.choose("pairs");
      await studio.button("run.run").click();
      await expect(studio.page.getByRole("treeitem").first()).toBeVisible();
    },
    title: (studio) => studio.t("running.title"),
  },
  Cancelled: {
    reach: async (studio) => {
      await studio.choose("pairs");
      await studio.button("run.run").click();
      await expect(studio.page.getByRole("treeitem").first()).toBeVisible();
      await studio.button("run.cancel").click();
    },
    title: (studio) => new RegExp(studio.t("cancelled.title", { time: "@" }).replace("@", ".+")),
  },
  Error: {
    reach: async (studio) => {
      await studio.write(sql.replace("k.instrument", "k.instrment"));
      await studio.run();
    },
    title: () => /instrment/,
  },
  Errors: { reach: (studio) => studio.go("errors"), title: (studio) => studio.t("errors.title") },
  Spill: {
    reach: async (studio) => {
      await studio.go("timeline");
      await studio.button("example.spill").click();
      await studio.go("studio");
    },
    title: () => /16/,
  },
  Memory: {
    reach: async (studio) => {
      await studio.page.getByRole("combobox", { name: studio.t("budget.label") }).selectOption({ label: "64\u00a0KB" });
      await studio.run();
    },
    title: () => /12.KB/,
  },
  Temel: { reach: (studio) => studio.go("marks"), title: (studio) => studio.t("marks.title") },
};

const pictures = process.env["PICTURES"];
for (const [name, { reach, engine, title }] of Object.entries(states)) {
  for (const language of ["en", "tr"] satisfies Language[]) {
    for (const size of [desktop, phone]) {
      test(`${name} in ${language} at ${size.width}`, async ({ page }) => {
        await page.setViewportSize(size);
        if (engine === "waits") await page.route("**/quarry.wasm", () => undefined);
        const studio = await Studio.open(page, language);
        if (engine !== "waits") await studio.ready();
        await reach?.(studio);
        await expect(studio.title()).toHaveText(title(studio));
        await expect(page.locator("html")).toHaveAttribute("lang", language);

        const wider = await page.evaluate(() => document.documentElement.scrollWidth - innerWidth);
        expect(wider).toBeLessThanOrEqual(0);
        expect(await page.locator("body").innerText()).not.toMatch(/\{\w+\}|undefined|NaN/);
        const { violations } = await new AxeBuilder({ page })
          .withTags(["wcag2a", "wcag2aa", "wcag21a", "wcag21aa", "wcag22aa", "best-practice"])
          .analyze();
        expect(violations.map(({ id, nodes }) => `${id}: ${nodes.map((node) => node.html.slice(0, 160)).join(" | ")}`)).toEqual([]);
        if (pictures)
          await page.screenshot({ path: `${pictures}/${name}-${language}-${size.width}.png`, fullPage: size === phone });
      });
    }
  }
}
