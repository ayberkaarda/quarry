import { expect, Studio, test } from "./page.ts";

const markup = `<img src=x onerror="window.broken=1"><script>window.broken=1</script>`;

test("text from a query, a file and a trace is never markup", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.write(`SELECT '${markup}' AS "${markup.replaceAll('"', '""')}", count(*) FROM stations`);
  await studio.run();
  await expect(page.getByRole("cell").first()).toHaveText(markup);

  await studio.csv(`${markup.replaceAll(/[/"]/g, "")}.csv`, `a,"${markup.replaceAll('"', '""')}"\n1,"${markup.replaceAll('"', '""')}"\n`);
  await expect(studio.title()).toContainText("<img");
  await studio.button("csv.load").click();
  await expect(page.getByRole("heading", { name: studio.t("storage.title") })).toBeVisible();

  await studio.go("timeline");
  const trace = await page.evaluate(async () => (await fetch("./examples/instruments-8-workers.json")).text());
  await page.locator('input[type="file"][accept*="json"]').first().setInputFiles({
    name: "trace.json",
    mimeType: "application/json",
    buffer: Buffer.from(trace.replaceAll("plays", markup.replaceAll('"', "'"))),
  });
  await studio.go("studio");
  await expect(page.getByRole("treeitem").first()).toBeVisible();
  await studio.go("stages");
  expect(await page.evaluate(() => ["broken" in window, document.querySelectorAll("#root img, #root script").length])).toEqual([false, 0]);
});

test("a file that is no plan is refused with a reason", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.go("timeline");
  for (const content of ["", "{", "[]", '{"version":99}', `{"version":3,"steps":${"[".repeat(5000)}`]) {
    await page.locator('input[type="file"][accept*="json"]').first().setInputFiles({
      name: "trace.json",
      mimeType: "application/json",
      buffer: Buffer.from(content),
    });
    await expect(page.getByRole("alert")).toContainText(studio.t("timeline.wrongFile"));
  }
});

test("an engine that cannot be loaded is explained and can be started again", async ({ page, watched }) => {
  await page.route("**/quarry.wasm", (route) => route.fulfill({ status: 404 }));
  const studio = await Studio.open(page);
  await expect(studio.button("ended.restart")).toBeVisible();
  await page.unroute("**/quarry.wasm");
  await studio.button("ended.restart").click();
  await studio.ready();
  await studio.run();
  await expect(studio.title()).toHaveText(/ms/);
  // The browser itself writes the 404 down.
  expect(watched.filter((problem) => !problem.includes("404"))).toEqual([]);
  watched.length = 0;
});

test("the language is kept for the next visit, and the query stays when it is changed", async ({ page }) => {
  const studio = await (await Studio.open(page)).ready();
  await studio.write("SELECT 1 AS one");
  await page.getByRole("button", { name: "Türkçe" }).click();
  await expect(page.locator("html")).toHaveAttribute("lang", "tr");
  await expect(page.locator(".cm-content")).toHaveText("SELECT 1 AS one");
  await page.reload();
  await expect(page.getByRole("button", { name: "English" })).toBeVisible();
});
