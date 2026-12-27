import { expect, test } from "vitest";
import { samples } from "../samples.ts";
import { createTexts, initialLanguage, texts, type Key } from "./index.ts";
import { translateChoice, translateMessage, translateReason } from "./messages.ts";

const places = (text: string) => [...new Set([...text.matchAll(/\{\w+\}/g)].map(([place]) => place))].sort();
const [english, turkish] = [createTexts("en"), createTexts("tr")];

test("both languages have the same texts with the same places", () => {
  expect(Object.keys(texts.tr)).toEqual(Object.keys(texts.en));
  for (const [key, text] of Object.entries(texts.en)) {
    expect(places(texts.tr[key as Key]), key).toEqual(places(text));
    expect(texts.tr[key as Key].trim(), key).not.toBe("");
  }
});

test("every sample query has a name in both languages", () => {
  for (const { id } of samples) expect(texts.en, id).toHaveProperty([`sample.${id}`]);
  expect(new Set(samples.map(({ id }) => id)).size).toBe(samples.length);
});

test("values are filled in, and the text for one is used for one", () => {
  expect(english.t("message.createdWith", { name: "a", n: 1 })).toBe("Table a created with 1 row");
  expect(english.t("message.createdWith", { name: "a", n: 1200 })).toBe("Table a created with 1,200 rows");
  expect(turkish.t("message.createdWith", { name: "a", n: 1200 })).toContain("1.200");
  expect(english.t("message.created")).toContain("{name}");
});

test("numbers and dates are written the way the language does it", () => {
  expect([english.time(66.52), turkish.time(66.52)]).toEqual(["66.52\u00a0ms", "66,52\u00a0ms"]);
  expect([english.milliseconds(0), english.milliseconds(0.004), english.milliseconds(1234.5)]).toEqual(["<0.1", "<0.01", "1,235"]);
  expect([english.bytes(500), english.bytes(5 * 1024), turkish.bytes(1.5 * 1024 ** 2)]).toEqual([
    "<1\u00a0KB",
    "5.0\u00a0KB",
    "1,50\u00a0MB",
  ]);
  expect([english.factor(19.21), english.factor(2610)]).toEqual(["19.2×", "2,610×"]);
  expect([english.date("2026-06-04"), turkish.date("2026-06-04"), english.date("none")]).toEqual([
    "Jun 4, 2026",
    "4 Haz 2026",
    "none",
  ]);
  expect(english.list(["1", "2", "3"])).toBe("1, 2 and 3");
});

test("a stored language wins over the one of the browser", () => {
  expect(initialLanguage("en", "tr-TR")).toBe("en");
  expect(initialLanguage(null, "tr-TR")).toBe("tr");
  expect(initialLanguage("xx", "de-DE")).toBe("en");
});

test("messages of the engine are translated, and unknown ones are marked as English", () => {
  const message = (text: string) => translateMessage(text, turkish);
  expect(message("there is no column instrment")).toEqual({ text: expect.stringContaining("instrment") as string, language: undefined });
  expect(message("the result has more than 1000000 rows and was stopped").text).toContain("1.000.000");
  expect(message("something new")).toEqual({ text: "Something new", language: "en" });
  expect(translateMessage("something new", english).language).toBeUndefined();
});

test("reasons for a row and for an encoding are translated", () => {
  expect(translateReason("October has 31 days", turkish).text).toContain("Ekim");
  expect(translateReason("October has 31 days", english).text).toBe("October has 31 days");
  const sizes = "expected bytes: run length 462, frame of reference 21002, plain 95984; plain was larger than expected in 2";
  expect(translateChoice(sizes, english).text).toBe("smallest of 3; next is frame of reference, 21\u00a0KB");
  expect(translateChoice("expected bytes: plain 8", english).text).toBe("expected bytes: plain 8");
});
