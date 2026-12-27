import { join } from "node:path";
import { defineConfig, devices } from "@playwright/test";

const port = process.env["QUARRY_ENGINE_PORT"] ?? "4184";
const config = join(import.meta.dirname, "vite.config.ts");
const vite = (command: string) => `pnpm exec vite ${command} --config "${config}"`;
// Others have to be installed first: QUARRY_BROWSERS="chromium firefox webkit".
const browsers = (process.env["QUARRY_BROWSERS"] ?? "chromium").split(" ");
const known = { chromium: "Desktop Chrome", firefox: "Desktop Firefox", webkit: "Desktop Safari" };

export default defineConfig({
  testDir: ".",
  outputDir: join(import.meta.dirname, "../../../test-results/engine"),
  forbidOnly: Boolean(process.env["CI"]),
  reporter: "line",
  // Times are measured, so nothing else should run.
  workers: 1,
  use: { baseURL: `http://127.0.0.1:${port}/` },
  webServer: {
    command: `${vite("build")} --logLevel warn && ${vite("preview")} --host 127.0.0.1 --strictPort --port ${port}`,
    url: `http://127.0.0.1:${port}/`,
  },
  projects: Object.entries(known)
    .filter(([name]) => browsers.includes(name))
    .map(([name, device]) => ({ name, use: devices[device] ?? {} })),
});
