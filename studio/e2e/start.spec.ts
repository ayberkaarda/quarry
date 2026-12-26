import { AxeBuilder } from "@axe-core/playwright";
import { expect, test } from "@playwright/test";

test("the engine starts in the browser and nothing leaves the page", async ({ page, baseURL }) => {
  const foreign: string[] = [];
  const problems: string[] = [];
  page.on("request", (request) => {
    if (!request.url().startsWith(baseURL ?? "")) foreign.push(request.url());
  });
  page.on("pageerror", (error) => problems.push(error.message));
  page.on("console", (message) => {
    if (message.type() === "error") problems.push(message.text());
  });
  await page.goto("./");
  await expect(page.getByRole("status")).toHaveText(/^Engine \d+\.\d+\.\d+ runs in this browser/);
  const { violations } = await new AxeBuilder({ page }).analyze();
  expect(violations).toEqual([]);
  expect(foreign).toEqual([]);
  expect(problems).toEqual([]);
});

test("the language can be changed and is kept", async ({ page }) => {
  await page.goto("./");
  await page.getByLabel("Language").selectOption("tr");
  await expect(page.getByRole("status")).toHaveText(/bu tarayıcıda çalışıyor/);
  await page.reload();
  await expect(page.locator("html")).toHaveAttribute("lang", "tr");
});

test("an engine that is missing is explained", async ({ page }) => {
  await page.route("**/engine/quarry.wasm", (route) => route.fulfill({ status: 404 }));
  await page.goto("./");
  await expect(page.getByRole("status")).toHaveText(/could not be loaded/);
});
