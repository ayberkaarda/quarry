import tailwindcss from "@tailwindcss/vite";
import react from "@vitejs/plugin-react";
import type { Plugin } from "vite";
import { defineConfig } from "vitest/config";
import { offline } from "./scripts/offline.ts";

/** The development server puts styles into the page itself. The built page never does, and its policy forbids it. */
const inlineStyles: Plugin = {
  name: "inline-styles",
  apply: "serve",
  transformIndexHtml: (html) => html.replace("style-src 'self'", "style-src 'self' 'unsafe-inline'"),
};

export default defineConfig({
  // An inlined file would become a data: address, which the content security policy forbids.
  base: "./",
  worker: { format: "es" },
  build: { assetsInlineLimit: 0, target: "es2023" },
  plugins: [react(), tailwindcss(), inlineStyles, offline()],
  test: { environment: "jsdom", include: ["src/**/*.test.{ts,tsx}"] },
});
