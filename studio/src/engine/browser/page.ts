// A page with nothing but the engine, for engine.spec.ts.
import { createEngine } from "../client.ts";
import { sampleQueries } from "../sample.ts";

const tools = { createEngine, sampleQueries };
declare global {
  interface Window {
    tools: typeof tools;
  }
}
window.tools = tools;
