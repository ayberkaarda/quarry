import { expect, test } from "vitest";
import { initialLanguage, texts, translate } from "./index.ts";

const places = (text: string) => [...text.matchAll(/\{\w+\}/g)].map(([place]) => place).sort();

test("both languages have the same texts with the same places", () => {
  expect(Object.keys(texts.tr)).toEqual(Object.keys(texts.en));
  for (const [key, text] of Object.entries(texts.en)) {
    expect(places(texts.tr[key as keyof typeof texts.tr]), key).toEqual(places(text));
  }
});

test("values are filled in and unknown places stay visible", () => {
  expect(translate("en", "engine.ready", { version: "1.2" })).toContain("Engine 1.2 runs");
  expect(translate("en", "engine.ready")).toContain("{version}");
});

test("a stored language wins over the one of the browser", () => {
  expect(initialLanguage("en", "tr-TR")).toBe("en");
  expect(initialLanguage(null, "tr-TR")).toBe("tr");
  expect(initialLanguage("xx", "de-DE")).toBe("en");
});
