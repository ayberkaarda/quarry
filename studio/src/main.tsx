import { createEngine } from "./engine/client.ts";
import { readPlanDocument } from "./engine/document.ts";
import { start } from "./start.tsx";

void start(createEngine(), readPlanDocument);
