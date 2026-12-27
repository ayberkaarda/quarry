import { expect, slower, Studio, test } from "./page.ts";

/** The times between the frames that the browser drew while `move` ran, from the shortest to the longest. */
const between = (values: number[], share: number) => values[Math.min(values.length - 1, Math.floor(values.length * share))] ?? 0;

test("a large plan moves and zooms at 60 frames per second", async ({ page }) => {
  test.skip(slower > 1, "a slowed page has other limits");
  const studio = await (await Studio.open(page)).ready();
  await studio.choose("every-region");
  await studio.run();
  const drawn = await page.locator("[data-plan]").getAttribute("data-plan");
  expect(Number(drawn)).toBeGreaterThanOrEqual(45);

  const frames = await page.evaluate(async () => {
    const box = document.querySelector("[data-viewport]");
    if (!box) throw new Error("there is no plan");
    const bounds = box.getBoundingClientRect();
    const times: number[] = [];
    let last = await new Promise<number>((done) => requestAnimationFrame(done));
    const levels = new Set<number>();
    for (let frame = 0; frame < 300; frame += 1) {
      // In, sideways, and out again over all levels of detail.
      if (frame < 100 || frame >= 200) {
        const [clientX, clientY] = [bounds.left + 300, bounds.top + 400];
        box.dispatchEvent(
          new WheelEvent("wheel", { ctrlKey: true, deltaY: frame < 100 ? -5 : 5, clientX, clientY, bubbles: true, cancelable: true }),
        );
      } else box.scrollBy(frame < 150 ? 14 : -14, frame < 150 ? 5 : -5);
      const now = await new Promise<number>((done) => requestAnimationFrame(done));
      times.push(now - last);
      levels.add(box.scrollWidth);
      last = now;
    }
    return { times, widths: levels.size };
  });
  expect(frames.widths).toBeGreaterThan(40);
  const sorted = frames.times.toSorted((a, b) => a - b);
  const all = sorted.reduce((sum, time) => sum + time, 0);
  const late = sorted.filter((time) => time > 25).length;
  const numbers = `${((1000 * sorted.length) / all).toFixed(1)} frames per second, median ${between(sorted, 0.5).toFixed(1)} ms, 95% ${between(sorted, 0.95).toFixed(1)} ms, longest ${between(sorted, 1).toFixed(1)} ms, ${late} late`;
  console.log(numbers);
  test.info().annotations.push({ type: "frames", description: numbers });
  expect(between(sorted, 0.5)).toBeLessThan(17.5);
  // A shared machine of the CI draws without a graphics card, so it gets more room.
  expect(late / sorted.length).toBeLessThan(process.env["CI"] ? 0.2 : 0.05);
});

test("a result with many rows has only a few of them in the page", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.choose("log");
  await studio.run();
  const table = page.getByRole("table", { name: studio.t("result.title") });
  const rows = Number(await table.getAttribute("aria-rowcount"));
  expect(rows).toBeGreaterThan(100_000);
  expect(await table.getByRole("row").count()).toBeLessThan(80);
  await table.evaluate((element) => {
    element.scrollTop = element.scrollHeight;
  });
  await expect(table.locator(`[aria-rowindex="${rows}"] [role="cell"]`).first()).not.toBeEmpty();
  expect(await table.getByRole("row").count()).toBeLessThan(80);
});

test("nothing moves by itself while the page loads and while a query runs", async ({ page }) => {
  await page.addInitScript(() => {
    const shifts: string[] = [];
    Object.assign(window, { shifts });
    new PerformanceObserver((list) => {
      for (const entry of list.getEntries() as (PerformanceEntry & { value: number; sources?: { node: Node | null }[] })[])
        shifts.push(`${entry.value.toFixed(4)} ${(entry.sources ?? []).map(({ node }) => (node instanceof Element ? node.outerHTML.slice(0, 80) : "")).join(" | ")}`);
    }).observe({ type: "layout-shift", buffered: true });
  });
  const studio = await (await Studio.open(page)).ready();
  await studio.run();
  const shifts = await page.evaluate(() => (window as unknown as { shifts: string[] }).shifts);
  const all = shifts.reduce((sum, shift) => sum + parseFloat(shift), 0);
  expect(all, shifts.join("\n")).toBeLessThan(0.01);
});
