import { readFileSync } from "node:fs";
import { join } from "node:path";
import { expect, test } from "vitest";
import { createTexts } from "../i18n/index.ts";
import { closestTo } from "../state/closest.ts";
import { colours, contrast, textOn } from "./colours.ts";
import { tokens } from "./sql.ts";
import { writeCell } from "./values.ts";

test("the colours are the ones of the style sheet", () => {
  const css = readFileSync(join(import.meta.dirname, "../style.css"), "utf8");
  for (const [name, value] of Object.entries(colours)) expect(css, name).toContain(`--color-${name}: ${value};`);
});

test("text and its background have enough contrast", () => {
  const { white, pane, selected, ink, second, quiet, literal, vermilion, focus } = colours;
  for (const ground of [white, pane, selected])
    for (const text of [ink, second, quiet, literal]) expect(contrast(text, ground), `${text} on ${ground}`).toBeGreaterThanOrEqual(4.5);
  expect(contrast(ink, vermilion)).toBeGreaterThanOrEqual(4.5);
  expect(contrast(colours.thin, white)).toBeGreaterThanOrEqual(3);
  expect(contrast(focus, white)).toBeGreaterThanOrEqual(3);
  expect(textOn(ink)).toBe(white);
  expect(textOn(vermilion)).toBe(ink);
});

test("words and values of a line are told apart", () => {
  const line = "WHERE a = 'it''s' AND b >= 20 -- and so on";
  expect(tokens(line).map((token) => token.text).join("")).toBe(line);
  expect(tokens(line).filter((token) => token.is === "word").map((token) => token.text)).toEqual(["WHERE", "AND"]);
  expect(tokens(line).filter((token) => token.is === "value").map((token) => token.text)).toEqual(["'it''s'", "20"]);
});

test("values are written for the language and lose no digit", () => {
  const [en, tr] = [createTexts("en"), createTexts("tr")];
  const decimal = { name: "price", type: "DECIMAL(38,2)" };
  expect(writeCell("-123456789012345678901234567890.10", decimal, en)).toBe("-123,456,789,012,345,678,901,234,567,890.10");
  expect(writeCell("1234.50", decimal, tr)).toBe("1.234,50");
  expect(writeCell("2026", { name: "release_year", type: "INTEGER" }, en)).toBe("2026");
  expect(writeCell("2026", { name: "plays", type: "INTEGER" }, en)).toBe("2,026");
  expect(writeCell(null, decimal, en)).toBe("NULL");
  expect(writeCell("NaN", { name: "x", type: "DOUBLE" }, en)).toBe("NaN");
});

test("only the last word of a name makes a number a name, and only a whole number", () => {
  const en = createTexts("en");
  const written = (name: string, type = "INTEGER") => writeCell("12345", { name, type }, en);
  for (const name of ["id", "track_id", "trackId", "ID", "release_year", "zip", "House No"]) expect(written(name), name).toBe("12345");
  for (const name of ["amount_paid", "bid", "casino", "valid", "monkey", "encode"]) expect(written(name), name).toBe("12,345");
  expect(writeCell("1234.50", { name: "amount_paid", type: "DECIMAL(10,2)" }, createTexts("tr"))).toBe("1.234,50");
  expect(writeCell("1234.50", { name: "unit_key", type: "DECIMAL(10,2)" }, createTexts("tr"))).toBe("1.234,50");
});

test("the closest word is close", () => {
  expect(closestTo("Cost", ["Border", "Coast", "Hills"])).toBe("Coast");
  expect(closestTo("Cost", ["Border", "Hills"])).toBeNull();
});
