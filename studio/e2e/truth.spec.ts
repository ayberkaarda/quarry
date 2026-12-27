// What the page says after a visitor was quick, changed the text or opened a strange file, with the real engine.
import { readFileSync } from "node:fs";
import type { PlanDocument } from "../src/plan/types.ts";
import { expect, requests, sql, Studio, test } from "./page.ts";

const pairs = "SELECT count(*) FROM plays a JOIN plays b ON a.track_id = b.track_id AND a.seconds < b.seconds";
const example = JSON.parse(
  readFileSync(new URL("../public/examples/instruments-8-workers.json", import.meta.url), "utf8"),
) as PlanDocument;

const open = async (studio: Studio, plan: unknown) => {
  await studio.go("timeline");
  await studio.page
    .locator('input[type="file"][accept*="json"]')
    .first()
    .setInputFiles({ name: "plan.json", mimeType: "application/json", buffer: Buffer.from(JSON.stringify(plan)) });
};

test("a run that is cancelled at once does not go on", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.choose("pairs");
  for (let turn = 0; turn < 2; turn += 1) {
    await page.evaluate(
      ([run, cancel]) => {
        const press = (name: string | undefined) => {
          const button = [...document.querySelectorAll("button")].find((one) => one.textContent.trim() === name);
          button?.click();
          return Boolean(button);
        };
        press(run);
        const again = () => {
          if (!press(cancel)) requestAnimationFrame(again);
        };
        again();
      },
      [studio.t("run.run"), studio.t("run.cancel")],
    );
    await expect(studio.title()).toHaveText(new RegExp(studio.t("cancelled.title", { time: "@" }).replace("@", ".+")), { timeout: 5000 });
    await expect(studio.button("run.run")).not.toHaveAttribute("aria-disabled", "true");
  }
  await studio.write(sql);
  await studio.run();
  await expect(studio.step("Scan plays")).toBeVisible();
});

test("a script that was cancelled tells what it has done", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  // The page does not say when the first statement is done. If it was not, the next round waits longer, and if the
  // whole script was already over, less long.
  const cancelled = new RegExp(studio.t("cancelled.title", { time: "@" }).replace("@", ".+"));
  let table = "";
  let [shortest, longest] = [0, Infinity];
  for (let [round, done] = [0, false]; !done; round += 1) {
    table = `kept_${round}`;
    await studio.write(`CREATE TABLE ${table} AS SELECT 1 AS a;\n${pairs}`);
    const wait = longest === Infinity ? Math.max(400, 2 * shortest) : (shortest + longest) / 2;
    const pressed = await page.evaluate(
      async ([run, cancel, time]) => {
        const button = (name: string) =>
          [...document.querySelectorAll("button")].find((one) => one.textContent.trim() === name);
        button(run)?.click();
        await new Promise((resolve) => setTimeout(resolve, time));
        const found = button(cancel);
        found?.click();
        return found !== undefined;
      },
      [studio.t("run.run"), studio.t("run.cancel"), wait] as const,
    );
    await expect(studio.button("run.cancel")).toBeHidden();
    if (pressed && cancelled.test((await studio.title().textContent()) ?? "")) {
      done = (await page.locator("main").textContent())?.includes(`Table ${table} created with 1 row`) ?? false;
      if (!done) shortest = wait;
    } else {
      longest = wait;
    }
  }
  await expect(page.locator("main")).not.toContainText(/Nothing of this run is kept|unchanged|The plan below/);
  await studio.write(`SELECT * FROM ${table}`);
  await studio.run();
  await expect(studio.step(`Scan ${table}`)).toBeVisible();
});

test("a run is cancelled while the columns of a new table are measured", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.choose("pairs");
  // Long enough to be still measured when the run begins.
  const [head = "", ...lines] = requests().trimEnd().split("\n");
  await studio.csv("requests.csv", [head, ...Array.from({ length: 12 }, () => lines.join("\n"))].join("\n"));
  await expect(studio.button("csv.load")).toBeVisible();
  await page.evaluate(
    async ([load, measuring = "", run, cancel]) => {
      const frame = () => new Promise(requestAnimationFrame);
      const press = async (name: string | undefined) => {
        for (;;) {
          const button = [...document.querySelectorAll("button")].find((one) => one.textContent.trim() === name);
          if (button) {
            button.click();
            return;
          }
          await frame();
        }
      };
      await press(load);
      while (!document.querySelector("main")?.textContent.includes(measuring)) await frame();
      location.hash = "#/studio";
      await press(run);
      await press(cancel);
    },
    [studio.t("csv.load"), studio.t("loaded.measuring"), studio.t("run.run"), studio.t("run.cancel")],
  );
  await expect(studio.title()).toHaveText(new RegExp(studio.t("cancelled.title", { time: "@" }).replace("@", ".+")), { timeout: 5000 });
  // The measurement was cancelled too, unless it was quicker, and can be asked for again.
  await studio.go("csv");
  const measured = page.getByRole("heading", { name: studio.t("storage.title") });
  const again = studio.button("loaded.measure");
  await expect(measured.or(again)).toBeVisible();
  if (await again.isVisible()) await again.click();
  await expect(measured).toBeVisible();
});

test("the way out of an error keeps what was written after it", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  const wrong = "SELECT nme FROM stations";
  await studio.write(wrong);
  await studio.run();
  await studio.write(`${wrong} WHERE region = 'Coast'`);
  await page.getByRole("button", { name: studio.t("failure.use", { name: "name" }) }).click();
  await expect(studio.editor()).toHaveText("SELECT name FROM stations WHERE region = 'Coast'");
});

test("names that the editor offers do not stay in front of the page after a run", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.write("SELECT name FROM stations s WHERE s.name > s.reg");
  await studio.run();
  await page.waitForTimeout(500);
  await expect(page.locator(".cm-tooltip-autocomplete")).toHaveCount(0);
  await studio.write("SELECT name FROM stations s ORDER BY s.name");
  await expect(page.locator(".cm-tooltip-autocomplete")).toBeVisible();
  await page.keyboard.press("ControlOrMeta+Enter");
  await expect(page.locator(".cm-tooltip-autocomplete")).toHaveCount(0);
});

test("a limit ends some steps early, and none of them is blamed for it", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.write("SELECT * FROM plays p JOIN stations s ON s.station_id = p.station_id LIMIT 10");
  await studio.run();
  await expect(studio.step("Scan plays")).toHaveAccessibleName(/stopped early/);
  await expect(studio.step("Scan stations")).toHaveAccessibleName(/as expected/);
  await expect(page.locator("main")).not.toContainText(/had nothing to do|too many expected|All 600,000 rows are read/);
  await studio.write("SELECT * FROM stations OFFSET 5");
  await studio.run();
  await expect(studio.step("Skip 5")).toHaveAccessibleName(/35 rows came/);
  await expect(page.locator("main")).not.toContainText(/First 0|no more than 0/);
  // The rows that are left out were read all the same.
  for (const query of ["SELECT * FROM stations OFFSET 100", "SELECT * FROM stations LIMIT 40", "SELECT name FROM stations LIMIT 3"]) {
    await studio.write(query);
    await studio.run();
    await expect(studio.step("Scan stations"), query).toHaveAccessibleName(/40 rows expected, 40 rows came, as expected/);
    await expect(page.locator("main"), query).not.toContainText(/too many expected|All 0 rows|stopped early/);
  }
});

test("a query that was only explained has stages and orders without times", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.write(`EXPLAIN ${sql}`);
  await studio.run();
  await studio.go("stages");
  await expect(studio.title()).toHaveText(/11.*12.*13/);
  await studio.go("why");
  await expect(studio.title()).toHaveText(studio.t("why.head.chosen", { n: 6 }));
  await expect(page.locator("main")).toContainText(studio.t("why.onlyExplained"));
  await expect(studio.button("why.force").first()).toHaveAttribute("aria-disabled", "true");
});

test("a damaged plan file is refused, and the tables stay", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.write("CREATE TABLE mine AS SELECT 1 AS a");
  await studio.run();
  const line = 200_000_000;
  const damaged = [
    { ...example, measured: { ...example.measured, threads: 5e9 } },
    { ...example, measured: { ...example.measured, threads: 3e6 } },
    { ...example, syntax: example.syntax.map((node) => ({ ...node, where: { ...node.where, line } })) },
  ];
  for (const plan of damaged) {
    await open(studio, plan);
    await expect(page.getByRole("alert")).toContainText(studio.t("timeline.wrongFile"));
    for (const view of ["timeline", "stages", "studio"] as const) {
      await studio.go(view);
      await expect(studio.title()).toBeVisible();
      await expect(studio.title()).not.toHaveText(studio.t("broken.title"));
    }
  }
  await studio.write("SELECT a FROM mine");
  await studio.run();
  await expect(studio.step("Scan mine")).toBeVisible();
});
