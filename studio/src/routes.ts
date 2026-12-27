import { useSyncExternalStore } from "react";

export const routes = ["studio", "why", "stages", "timeline", "csv", "errors", "marks"] as const;
export type Route = (typeof routes)[number];

/** The page is one file on any folder of a server, so the views live behind the #. */
export function routeOf(hash: string): Route {
  const name = /^#\/(\w+)/.exec(hash)?.[1];
  return routes.find((route) => route === name) ?? "studio";
}

function subscribe(listener: () => void): () => void {
  addEventListener("hashchange", listener);
  return () => {
    removeEventListener("hashchange", listener);
  };
}

export const useRoute = () => useSyncExternalStore(subscribe, () => routeOf(location.hash));
