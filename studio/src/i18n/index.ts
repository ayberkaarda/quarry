import en from "./en.json" with { type: "json" };
import tr from "./tr.json" with { type: "json" };

export type Key = keyof typeof en;
export type Language = "en" | "tr";

export const texts: Record<Language, Record<Key, string>> = { en, tr };

export function translate(language: Language, key: Key, values: Record<string, string> = {}): string {
  return texts[language][key].replace(/\{(\w+)\}/g, (whole, name: string) => values[name] ?? whole);
}

/** The language that was chosen before, or else the one of the browser. */
export function initialLanguage(stored: string | null, preferred: string): Language {
  if (stored === "en" || stored === "tr") return stored;
  return preferred.toLowerCase().startsWith("tr") ? "tr" : "en";
}
