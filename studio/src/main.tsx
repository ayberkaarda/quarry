import { StrictMode } from "react";
import { createRoot } from "react-dom/client";
import { wrap } from "comlink";
import { App } from "./App.tsx";
import type { WorkerApi } from "./worker.ts";
import "./style.css";

const worker = wrap<WorkerApi>(new Worker(new URL("./worker.ts", import.meta.url), { type: "module" }));
const open = () => worker.open(new URL("engine/quarry.mjs", document.baseURI).href);

const root = document.getElementById("root");
if (!root) throw new Error("the page has no root element");
createRoot(root).render(
  <StrictMode>
    <App open={open} />
  </StrictMode>,
);
