import { test as base, expect, type Page } from "@playwright/test";
import { createTexts, type Key, type Language, type Values } from "../src/i18n/index.ts";
import { firstSample, samples } from "../src/samples.ts";

export { expect };
export const phone = { width: 390, height: 844 };
export const desktop = { width: 1440, height: 900 };

/** How many times slower the page is made, to find tests that only pass on a fast computer. */
export const slower = Number(process.env["QUARRY_SLOWER"] ?? 1);

/** Every test fails if something goes to another server or if the page writes an error. */
export const test = base.extend<{ watched: string[] }>({
  watched: [
    async ({ page, baseURL }, use) => {
      if (slower > 1) await (await page.context().newCDPSession(page)).send("Emulation.setCPUThrottlingRate", { rate: slower });
      const problems: string[] = [];
      page.on("request", (request) => {
        const url = request.url();
        // A request in the engine is cancelled by taking back a blob: address, which never leaves the browser.
        if (!url.startsWith("blob:") && !url.startsWith(baseURL ?? "-")) problems.push(`request to ${url}`);
      });
      page.on("pageerror", (error) => problems.push(error.message));
      page.on("console", (message) => {
        if (message.type() === "error" || message.type() === "warning") problems.push(message.text());
      });
      await use(problems);
      expect(problems).toEqual([]);
    },
    { auto: true },
  ],
});

export const sql = samples.find(({ id }) => id === firstSample)?.sql ?? "";

/** The page in one language, with what a visitor does in it. */
export class Studio {
  readonly page: Page;
  readonly t: (key: Key, values?: Values) => string;

  constructor(page: Page, language: Language) {
    this.page = page;
    this.t = createTexts(language).t;
  }

  static async open(page: Page, language: Language = "en"): Promise<Studio> {
    const studio = new Studio(page, language);
    await page.addInitScript((chosen) => {
      if (!localStorage.getItem("quarry.language")) localStorage.setItem("quarry.language", chosen);
    }, language);
    await page.goto("./");
    return studio;
  }
  /** Waits until the tables are there. */
  async ready(): Promise<this> {
    await expect(this.button("run.run")).toBeVisible();
    await expect(this.button("run.run")).not.toHaveAttribute("aria-disabled", "true", { timeout: 30_000 });
    return this;
  }

  button = (key: Key, values?: Values) => this.page.getByRole("button", { name: this.t(key, values), exact: true });
  title = () => this.page.getByRole("heading", { level: 1 });
  status = () => this.page.getByRole("status");
  editor = () => this.page.getByRole("textbox", { name: this.t("query.editor") });
  step = (name: string) => this.page.getByRole("treeitem", { name });

  async go(view: "studio" | "why" | "stages" | "timeline" | "csv" | "errors" | "marks"): Promise<void> {
    await this.page.evaluate((hash) => {
      location.hash = hash;
    }, `#/${view}`);
  }
  async choose(id: string): Promise<void> {
    await this.page.getByRole("combobox", { name: this.t("query.samples") }).selectOption(id);
  }
  async write(text: string): Promise<void> {
    await this.editor().click();
    await this.page.keyboard.press("ControlOrMeta+a");
    await this.page.keyboard.press("Delete");
    await this.page.keyboard.insertText(text);
  }
  async run(): Promise<void> {
    await this.button("run.run").click();
    await expect(this.page.getByRole("timer")).toHaveCount(0, { timeout: 30_000 });
    await expect(this.button("run.run")).toBeVisible();
  }
  async csv(name: string, content: string): Promise<void> {
    await this.page.locator('input[type="file"][accept*="csv"]').first().setInputFiles({
      name,
      mimeType: "text/csv",
      buffer: Buffer.from(content),
    });
  }
}

/** Requests of listeners. Four of the rows have no meaning if `bad` is set. */
export function requests(bad = false): string {
  const words = ["More cello please", '"My favourite\nfrom the coast"', "Who plays the flute here?", '"The harp solo, please"', "More flute please"];
  const lines = ["request_id,track_id,asked_on,rating,answered,message"];
  let random = 7;
  for (let index = 1; index <= 24_000; index += 1) {
    random = (random * 48_271) % 2_147_483_647;
    const day = new Date(Date.UTC(2026, 8, 1) + Math.floor(index / 264) * 86_400_000).toISOString().slice(0, 10);
    const row = [index, (random % 30_000) + 1, day, ((random % 9) / 2 + 1).toFixed(1), random % 3 !== 0, words[random % 5]];
    if (bad && index === 9121) row[3] = "n/a";
    if (bad && index === 14_378) row[2] = "2026-10-32";
    if (bad && index === 19_006) row.splice(4);
    if (bad && index === 22_842) row[1] = "12 884";
    lines.push(row.join(","));
  }
  return `${lines.join("\n")}\n`;
}
