// Copies the engine that `just browser` has built to the place where the studio loads it.
import { copyFileSync, mkdirSync } from "node:fs";
import { join } from "node:path";

const root = join(import.meta.dirname, "../..");
const from = join(process.env["QUARRY_BUILD"] ?? join(root, "build"), "browser/wasm");
const to = join(root, "studio/public/engine");
mkdirSync(to, { recursive: true });
for (const file of ["quarry.mjs", "quarry.wasm"]) copyFileSync(join(from, file), join(to, file));
