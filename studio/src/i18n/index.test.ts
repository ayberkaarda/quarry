import { expect, test } from "vitest";
import { samples } from "../samples.ts";
import { createTexts, initialLanguage, texts, type Key } from "./index.ts";
import { translateChoice, translateMessage, translateReason } from "./messages.ts";

/** Turkish has one form for all numbers, so only the names of the values have to be the same. */
const places = (text: string) => [...new Set([...text.matchAll(/\{(\w+)\}/g)].map(([, name]) => name))].sort();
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

test("each number in a text has the word that fits to it", () => {
  const load = (good: number, n: number) => english.t("bad.load", { good, n });
  expect([load(1, 4), load(23_996, 4)]).toEqual(["Load 1 row, leave out 4", "Load 23,996 rows, leave out 4"]);
  expect(english.t("spoken.waiting", { name: "Scan a", expected: 1 })).toBe("Scan a, 1 row expected, not run yet");
  expect(english.t("spoken.waiting", { name: "Scan a" })).toBe("Scan a, {expected} {expected|row|rows} expected, not run yet");
});

test("small letters are for the words of a text and not for the names in it", () => {
  expect(turkish.small("step.join", { table: "IMPORTS" })).toBe("IMPORTS birleşimi");
  expect(english.small("step.join", { table: "IMPORTS" })).toBe("join IMPORTS");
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
  expect([english.date("0050-03-01"), turkish.date("0001-01-01"), english.date("0099-12-31 23:59:59")]).toEqual([
    "Mar 1, 0050",
    "1 Oca 0001",
    "Dec 31, 0099 23:59:59",
  ]);
});

test("numbers that nobody can read are short", () => {
  const { count, time, factor, bytes, milliseconds } = createTexts("en");
  expect([count(1e300), time(1e300), factor(1e300)]).toEqual(["1E300", "1E300\u00a0ms", "1E300×"]);
  expect(count(123_456_789_012_345)).toBe("123,456,789,012,345");
  expect(createTexts("tr").count(2.54e24)).toBe("2,5E24");
  for (const write of [count, time, factor, bytes, milliseconds]) expect(write(Number.MAX_VALUE).length).toBeLessThan(12);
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
