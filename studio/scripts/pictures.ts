// Takes the pictures of the two READMEs from the built studio, in a browser without a window.
// `pnpm build` comes first. `pnpm pictures film` makes only the recording, `pnpm pictures
// social` only the preview for links, and `pnpm pictures 02` only pictures with this number.
import { mkdirSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { chromium, type Browser, type Locator, type Page } from "@playwright/test";
import { preview } from "vite";
import { desktop, phone, requests, sql, Studio } from "../e2e/page.ts";
import type { Language } from "../src/i18n/index.ts";
import { pack, type Frame } from "./png.ts";

const root = join(import.meta.dirname, "..");
const folder = join(root, "../docs/screenshots");
const server = await preview({ root, base: "/quarry/", preview: { host: "127.0.0.1", port: 4184, strictPort: true }, logLevel: "error" });
const address = "http://127.0.0.1:4184/quarry/";

interface Picture {
  phone?: boolean;
  reach: (studio: Studio) => Promise<void>;
}

/** The first run warms the engine, and the second one is like all the later ones. */
const run = async (studio: Studio) => {
  await studio.run();
  await studio.run();
};
const force = async (studio: Studio) => {
  await run(studio);
  await studio.go("why");
  await studio.button("why.force").last().click();
  await studio.page.locator("[data-plan]").nth(1).waitFor();
};
const workers = async (studio: Studio) => {
  await run(studio);
  await studio.go("timeline");
  await studio.button("example.workers").click();
  await studio.page.getByText(studio.t("timeline.worker", { n: 8 }), { exact: true }).waitFor();
};

const pictures: Record<string, Picture> = {
  "01-studio": { reach: run },
  "02-why": { reach: force },
  "03-stages": {
    reach: async (studio) => {
      await run(studio);
      await studio.go("stages");
    },
  },
  "04-timeline": { reach: workers },
  "05-large": {
    reach: async (studio) => {
      await studio.choose("every-region");
      await run(studio);
      await studio.page.locator("[data-viewport]").waitFor();
    },
  },
  "06-memory": {
    reach: async (studio) => {
      await studio.go("timeline");
      await studio.button("example.spill").click();
      await studio.go("studio");
      await studio.page.getByRole("heading", { level: 1, name: /16/ }).waitFor();
    },
  },
  "07-csv": {
    reach: async (studio) => {
      await studio.csv("requests.csv", requests(true));
      await studio.button("csv.load").click();
      await studio.button("bad.load", { good: 23_996, n: 4 }).waitFor();
    },
  },
  "08-error": {
    reach: async (studio) => {
      await studio.write(sql.replace("k.instrument", "k.instrment"));
      await studio.run();
    },
  },
  "09-phone-studio": { phone: true, reach: run },
  "10-phone-why": { phone: true, reach: force },
  "11-phone-timeline": { phone: true, reach: workers },
};

const open = async (browser: Browser, language: Language, small = false, scale = 2) => {
  const context = await browser.newContext({
    baseURL: address,
    viewport: small ? phone : desktop,
    deviceScaleFactor: scale,
    locale: language,
    serviceWorkers: "block",
  });
  return (await Studio.open(await context.newPage(), language)).ready();
};

/** After the letters are there, and without a cursor that blinks. */
const settle = async (page: Page) => {
  await page.evaluate(async () => {
    await document.fonts.ready;
    if (document.activeElement instanceof HTMLElement) document.activeElement.blur();
  });
  await page.mouse.move(0, 0);
  await page.waitForTimeout(300);
};

async function take(browser: Browser, language: Language, wanted: string): Promise<void> {
  mkdirSync(join(folder, language), { recursive: true });
  for (const [name, { phone: small, reach }] of Object.entries(pictures)) {
    if (!name.startsWith(wanted)) continue;
    const studio = await open(browser, language, small);
    await reach(studio);
    await settle(studio.page);
    await studio.page.evaluate(() => {
      scrollTo(0, 0);
    });
    writeFileSync(join(folder, language, `${name}.png`), pack([{ png: await studio.page.screenshot(), time: 0 }]));
    await studio.page.context().close();
    console.log(language, name);
  }
}

/** What other sites show for a link to the repository: the name, and the plan of the first query as the studio draws it. */
async function social(browser: Browser): Promise<void> {
  const studio = await open(browser, "en", false, 1);
  const { page } = studio;
  await run(studio);
  await settle(page);
  await page.setViewportSize({ width: 1280, height: 640 + 260 });
  await page.waitForTimeout(300);
  await page.evaluate(() => {
    const plan = document.querySelector<HTMLElement>("[data-plan]");
    if (!plan) throw new Error("there is no plan");
    const place = document.createElement("div");
    // Only the middle of the plan, large enough to be read in a small picture.
    for (const label of plan.querySelectorAll("[role=listitem] + div")) if (/^Scan [cst]/.test(label.textContent)) label.remove();
    Object.assign(place.style, { position: "absolute", left: "600px", top: "-172px", transform: "scale(1.25)", transformOrigin: "0 0" });
    place.append(plan);
    const words = document.createElement("div");
    Object.assign(words.style, { position: "absolute", left: "64px", top: "64px", width: "500px", height: "512px", display: "flex", flexDirection: "column" });
    const line = (text: string, style: Partial<CSSStyleDeclaration>, display = false) => {
      const node = document.createElement("div");
      node.textContent = text;
      if (display) node.className = "display";
      Object.assign(node.style, style);
      words.append(node);
    };
    line("QUARRY", { fontSize: "132px", lineHeight: "112px", fontWeight: "800" }, true);
    line("A columnar SQL engine that shows why a plan was chosen", { fontSize: "38px", lineHeight: "46px", marginTop: "36px", fontWeight: "600", textWrap: "balance" });
    line("C++23 from scratch, native and in the browser", { fontSize: "24px", lineHeight: "32px", marginTop: "auto" });
    document.body.replaceChildren(words, place);
    Object.assign(document.body.style, { background: "#fff", margin: "0", height: "640px", overflow: "hidden" });
  });
  await page.setViewportSize({ width: 1280, height: 640 });
  writeFileSync(join(folder, "../social-preview.png"), pack([{ png: await page.screenshot(), time: 0 }]));
  await page.context().close();
  console.log("social");
}

/** From the first run to a plan that lost. */
async function film(browser: Browser): Promise<void> {
  const studio = await open(browser, "en", false, 1);
  const { page } = studio;
  await settle(page);
  const frames: Frame[] = [];
  const show = async (time: number) => {
    frames.push({ png: await page.screenshot(), time });
  };
  let [x, y] = [560, 500];
  /** A screenshot has no pointer, so the page draws one. */
  const point = async () => {
    await page.mouse.move(x, y);
    await page.evaluate(
      ([left, top]) => {
        let pointer = document.getElementById("film-pointer");
        if (!pointer) {
          const draw = (name: string, all: Record<string, string>) => {
            const node = document.createElementNS("http://www.w3.org/2000/svg", name);
            for (const [key, value] of Object.entries(all)) node.setAttribute(key, value);
            return node;
          };
          pointer = document.createElement("div");
          pointer.id = "film-pointer";
          const arrow = draw("svg", { width: "22", height: "28", viewBox: "0 0 22 28" });
          arrow.append(draw("path", { d: "M2 2v20l5-5 4 9 4-2-4-8h7z", fill: "#fff", stroke: "#000", "stroke-width": "1.5" }));
          pointer.append(arrow);
          Object.assign(pointer.style, { position: "fixed", zIndex: "9999", pointerEvents: "none" });
          document.documentElement.append(pointer);
        }
        Object.assign(pointer.style, { left: `${left}px`, top: `${top}px` });
      },
      [x, y] as const,
    );
  };
  const click = async (target: Locator, done: () => Promise<unknown>, time: number) => {
    await target.scrollIntoViewIfNeeded();
    const box = await target.boundingBox();
    if (!box) throw new Error("the target is not visible");
    const [fromX, fromY] = [x, y];
    const steps = 9;
    for (let step = 1; step <= steps; step += 1) {
      const way = 0.5 - 0.5 * Math.cos((Math.PI * step) / steps);
      x = Math.round(fromX + (box.x + box.width * 0.6 - fromX) * way);
      y = Math.round(fromY + (box.y + box.height * 0.6 - fromY) * way);
      await point();
      await show(50);
    }
    await show(400);
    await page.mouse.click(x, y);
    await done();
    await page.waitForTimeout(400);
    await show(time);
  };
  const link = (name: string) => page.getByRole("link", { name, exact: true }).first();

  await point();
  await show(1800);
  await click(studio.button("run.run"), () => studio.step("Join tracks").waitFor(), 4500);
  await click(link(studio.t("nav.why")), () => studio.button("why.force").first().waitFor(), 2500);
  await click(studio.button("why.force").last(), () => page.locator("[data-plan]").nth(1).waitFor(), 4500);
  await click(link(studio.t("nav.stages")), () => page.getByRole("heading", { level: 1, name: /13/ }).waitFor(), 4000);
  await page.context().close();
  mkdirSync(folder, { recursive: true });
  writeFileSync(join(folder, "demo.png"), pack(frames));
  console.log("film", frames.length);
}

const wanted = process.argv[2] ?? "";
const browser = await chromium.launch();
try {
  if (wanted !== "film" && wanted !== "social") for (const language of ["en", "tr"] as const) await take(browser, language, wanted);
  if (wanted === "" || wanted === "film") await film(browser);
  if (wanted === "" || wanted === "social") await social(browser);
} finally {
  await browser.close();
  await server.close();
}
