import { StrictMode } from "react";
import { createRoot } from "react-dom/client";
import { App } from "./App.tsx";
import type { StudioEngine } from "./engine/api.ts";
import { initialLanguage } from "./i18n/index.ts";
import { samples } from "./samples.ts";
import { createStudio, type StudioServices } from "./state/studio.ts";
import "./style.css";

const languageKey = "quarry.language";

/** Browsers can forbid the storage. Then the choice only holds for this visit. */
function stored(): string | null {
  try {
    return localStorage.getItem(languageKey);
  } catch {
    return null;
  }
}
function store(language: string): void {
  try {
    localStorage.setItem(languageKey, language);
  } catch {
    // The next visit begins with the language of the browser again.
  }
}

/** Text that is drawn in another font first would move everything a moment later. */
async function fontsReady(): Promise<void> {
  const wanted = ['400 15px "Instrument Sans"', '800 46px "Sofia Sans Condensed"', '400 13px "Spline Sans Mono"'];
  const all = Promise.allSettled(wanted.map((font) => document.fonts.load(font, "Aağ")));
  const enough = new Promise((done) => setTimeout(done, 2000));
  await Promise.race([all, enough]);
}

async function loadExample(file: string): Promise<string | null> {
  try {
    const answer = await fetch(`./examples/${file}`);
    return answer.ok ? await answer.text() : null;
  } catch {
    return null;
  }
}

/** After the first visit the page works without a network. Only a build has the file. */
function keepForOffline(): void {
  if (!import.meta.env.PROD || !("serviceWorker" in navigator)) return;
  // Without it everything else works, as long as there is a network.
  navigator.serviceWorker.register("./offline.js").catch(() => undefined);
}

export async function start(engine: StudioEngine, readPlan: StudioServices["readPlan"]): Promise<void> {
  const root = document.getElementById("root");
  if (!root) throw new Error("the page has no root element");
  const studio = createStudio({ engine, readPlan, loadExample, samples });
  void studio.start();
  await fontsReady();
  createRoot(root).render(
    <StrictMode>
      <App studio={studio} language={initialLanguage(stored(), navigator.language)} onLanguage={store} />
    </StrictMode>,
  );
  keepForOffline();
}
