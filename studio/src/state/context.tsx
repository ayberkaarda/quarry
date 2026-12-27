import { createContext, use, useSyncExternalStore } from "react";
import type { Studio, StudioState } from "./studio.ts";

export const StudioContext = createContext<Studio | null>(null);

export function useStudio(): Studio {
  const studio = use(StudioContext);
  if (!studio) throw new Error("the page has no studio");
  return studio;
}

export function useStudioState(): StudioState {
  const studio = useStudio();
  return useSyncExternalStore(studio.subscribe, studio.getState);
}
