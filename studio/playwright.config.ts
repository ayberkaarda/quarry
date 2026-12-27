import { defineConfig, devices } from "@playwright/test";

const port = process.env["QUARRY_PORT"] ?? "4183";
// GitHub Pages serves the page from a folder too.
const address = `http://127.0.0.1:${port}/quarry/`;

export default defineConfig({
  testDir: "e2e",
  forbidOnly: Boolean(process.env["CI"]),
  workers: 2,
  reporter: "line",
  use: { baseURL: address, locale: "en-US", trace: "retain-on-failure" },
  webServer: {
    command: `pnpm exec vite preview --host 127.0.0.1 --strictPort --port ${port} --base /quarry/`,
    url: address,
  },
  projects: [{ name: "chromium", use: { ...devices["Desktop Chrome"], viewport: { width: 1440, height: 900 } } }],
});
