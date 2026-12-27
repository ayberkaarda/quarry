import { expect, requests, Studio, test } from "./page.ts";

test("after the first visit everything works without a network", async ({ page, context }) => {
  const studio = await (await Studio.open(page)).ready();
  await page.evaluate(async () => {
    await navigator.serviceWorker.ready;
  });
  await expect.poll(() => page.evaluate(() => navigator.serviceWorker.controller !== null)).toBe(true);
  await context.setOffline(true);
  await page.reload();
  await studio.ready();
  await studio.run();
  await expect(studio.title()).toHaveText(/ms/);
  await studio.go("timeline");
  await studio.button("example.workers").click();
  await expect(page.getByText(studio.t("timeline.worker", { n: 8 }), { exact: true })).toBeVisible();
  const licences = await page.evaluate(async () => (await fetch("./licences.txt")).text());
  for (const name of ["react", "@codemirror/view", "Spline Sans Mono", "musl", "Emscripten"]) expect(licences).toContain(name);
});

test("no request leaves the page after it is loaded", async ({ page, context }) => {
  const studio = await (await Studio.open(page)).ready();
  await page.evaluate(async () => {
    await navigator.serviceWorker.ready;
  });
  await expect.poll(() => page.evaluate(() => navigator.serviceWorker.controller !== null)).toBe(true);
  const asked: string[] = [];
  context.on("request", (request) => {
    // What the worker for offline use answers from its own files never reaches the network.
    void request.response().then((response) => {
      if (!request.url().startsWith("blob:") && !response?.fromServiceWorker()) asked.push(request.url());
    });
  });
  await studio.run();
  await studio.go("why");
  await studio.button("why.force").first().click();
  await expect(page.locator("[data-plan]")).toHaveCount(2);
  await studio.go("stages");
  await studio.go("timeline");
  await studio.button("example.spill").click();
  await studio.go("studio");
  await studio.csv("requests.csv", requests());
  await studio.button("csv.load").click();
  await expect(studio.title()).toHaveText(/became/);
  await studio.go("studio");
  await studio.choose("pairs");
  await studio.button("run.run").click();
  await studio.button("run.cancel").click();
  await expect(studio.title()).toHaveText(/Cancelled/);
  expect(asked).toEqual([]);
});

test("the policy of the page allows nothing from elsewhere", async ({ page, watched }) => {
  await Studio.open(page);
  const policy = (await page.locator('meta[http-equiv="Content-Security-Policy"]').getAttribute("content")) ?? "";
  expect(policy).toContain("default-src 'none'");
  expect(policy).not.toMatch(/https?:|unsafe-inline|'unsafe-eval'|\*/);
  const reached = await page.evaluate(() => fetch("https://example.com/").then(() => true, () => false));
  expect(reached).toBe(false);
  // The browser says that it was blocked.
  expect(watched.every((problem) => problem.includes("Content Security Policy") || problem === "request to https://example.com/")).toBe(true);
  watched.length = 0;
});
