/** Plans that the native engine has written for the sample tables. They are files next to the page. */
export interface Example {
  id: "workers" | "spill";
  file: string;
}

export const examples: readonly Example[] = [
  { id: "workers", file: "instruments-8-workers.json" },
  { id: "spill", file: "instruments-small-memory.json" },
];
