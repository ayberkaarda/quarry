import { defineConfig, devices } from "@playwright/test";

const port = process.env["QUARRY_PORT"] ?? "4183";

export default defineConfig({
  testDir: "e2e",
  forbidOnly: Boolean(process.env["CI"]),
  reporter: "line",
  use: { baseURL: `http://127.0.0.1:${port}/`, locale: "en-US", trace: "retain-on-failure" },
  webServer: {
    command: `pnpm exec vite preview --host 127.0.0.1 --strictPort --port ${port}`,
    url: `http://127.0.0.1:${port}/`,
  },
  projects: [{ name: "chromium", use: { ...devices["Desktop Chrome"], viewport: { width: 1440, height: 900 } } }],
});
