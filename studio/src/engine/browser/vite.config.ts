import { join } from "node:path";
import { defineConfig } from "vite";

const studio = join(import.meta.dirname, "../../..");

export default defineConfig({
  root: import.meta.dirname,
  base: "./",
  publicDir: join(studio, "public"),
  worker: { format: "es" },
  build: {
    outDir: join(studio, "test-results/engine-page"),
    emptyOutDir: true,
    assetsInlineLimit: 0,
    target: "es2023",
  },
});
