import { expect, sql, Studio, test } from "./page.ts";

test("a query is written, run and looked at without a mouse", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await page.keyboard.press("Tab");
  await expect(studio.button("nav.skip")).toBeFocused();
  await page.keyboard.press("Enter");
  await page.keyboard.press("Tab");
  await expect(page.getByRole("combobox", { name: studio.t("query.samples") })).toBeFocused();
  await page.keyboard.press("Tab");
  await expect(studio.editor()).toBeFocused();
  await page.keyboard.press("Control+Enter");
  await expect(studio.title()).toHaveText(/ms/);

  // The editor keeps Tab for the page, so nobody is caught in it.
  await page.keyboard.press("Tab");
  await expect(studio.button("run.run")).toBeFocused();

  const tree = page.getByRole("tree");
  // Which step is the slowest, and so the selected one, depends on the machine.
  const selected = tree.getByRole("treeitem", { selected: true });
  await expect(selected).toHaveCount(1);
  await selected.focus();
  await expect(selected).toBeFocused();
  await page.keyboard.press("Home");
  await expect(studio.step("Top 8")).toBeFocused();
  await page.keyboard.press("ArrowRight");
  await expect(studio.step("Aggregate")).toBeFocused();
  await expect(studio.step("Aggregate")).toHaveAttribute("aria-level", "2");
  await expect(page.getByRole("region", { name: studio.t("detail.label") })).toContainText("Aggregate");
  await page.keyboard.press("ArrowLeft");
  await expect(studio.step("Top 8")).toBeFocused();
  await page.keyboard.press("End");
  await expect(studio.step("Scan plays")).toBeFocused();
});

test("parts of a large plan are folded and opened with the arrows", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.choose("every-region");
  await studio.run();
  const items = page.getByRole("treeitem");
  const all = await items.count();
  expect(all).toBeGreaterThan(40);
  const part = page.locator('[role="treeitem"][aria-expanded="true"]').first();
  const step = await part.getAttribute("data-step");
  await part.focus();
  await page.keyboard.press("ArrowLeft");
  await expect(page.locator(`[data-step="${step ?? ""}"]`)).toHaveAttribute("aria-expanded", "false");
  expect(await items.count()).toBeLessThan(all);
  await page.keyboard.press("ArrowRight");
  await expect(items).toHaveCount(all);
});

test("the focus can be seen on everything that has it", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.run();
  for (const view of ["studio", "why", "stages", "timeline", "csv", "errors", "marks"] as const) {
    const title = await page.title();
    await studio.go(view);
    // The page sets its title and then moves the focus to the new view. A Tab before that would be lost.
    if (view !== "studio") await expect(page).not.toHaveTitle(title);
    let seen = 0;
    // A new view leaves the starting point where it was, so the way goes once past the end of the page.
    let ends = 0;
    for (let press = 0; press < 80 && ends < 2; press += 1) {
      await page.keyboard.press("Tab");
      const found = await page.evaluate((view) => {
        let element = document.activeElement;
        while (element?.shadowRoot?.activeElement) element = element.shadowRoot.activeElement;
        if (!(element instanceof HTMLElement) || element === document.body) return "end";
        if (element.dataset["seen"] === view) return null;
        element.dataset["seen"] = view;
        // The frame of the editor is around it, because its text has no box of its own.
        const framed = element.closest(".cm-editor") ? document.querySelector("[data-editor]") : element;
        const { outlineStyle, outlineWidth } = getComputedStyle(framed ?? element);
        const ring = outlineStyle !== "none" && parseFloat(outlineWidth) >= 2;
        const { width, height } = element.getBoundingClientRect();
        return { name: element.outerHTML.slice(0, 140), ring, big: width >= 24 && height >= 24, link: element.tagName === "A" };
      }, view);
      if (found === "end") {
        ends += 1;
        continue;
      }
      if (!found) break;
      seen += 1;
      expect(found.ring, `${view}: ${found.name}`).toBe(true);
      if (!found.link) expect(found.big, `${view}: ${found.name}`).toBe(true);
    }
    expect(seen, view).toBeGreaterThan(5);
  }
});

test("an error is told, and its way out is one key away", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.write(sql.replace("k.instrument", "k.instrment"));
  await page.keyboard.press("Control+Enter");
  await expect(studio.title()).toContainText("instrment");
  const way = page.getByRole("button", { name: /instrument/ });
  await way.focus();
  await page.keyboard.press("Enter");
  await expect(studio.title()).toHaveText(/ms/);
  expect(await studio.editor().innerText()).toContain("SELECT k.instrument");
});
