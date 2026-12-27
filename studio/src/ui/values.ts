import type { Cell, ColumnInfo } from "../engine/api.ts";
import type { Texts } from "../i18n/index.ts";

export type Shape = "whole" | "decimal" | "text" | "date" | "boolean";

export function shapeOf(type: string): Shape {
  const name = type.toUpperCase();
  if (name === "INTEGER" || name === "BIGINT") return "whole";
  if (name.startsWith("DECIMAL") || name === "DOUBLE") return "decimal";
  if (name === "DATE" || name === "TIMESTAMP") return "date";
  return name === "BOOLEAN" ? "boolean" : "text";
}

export const isNumber = (shape: Shape) => shape === "whole" || shape === "decimal";

const names = new Set(["id", "key", "no", "code", "year", "zip"]);

/** 2,026 is a number of rows, and 2026 a year. Only the last word in the name of the column tells them apart. */
export function isName({ name, type }: ColumnInfo): boolean {
  if (shapeOf(type) !== "whole") return false;
  const word = name.split(/[^\p{L}\d]+|(?<=\p{Ll})(?=\p{Lu})/u).at(-1) ?? "";
  return names.has(word.toLowerCase());
}

/** A value as the language of the page writes it. Exact numbers stay exact, whatever their length is. */
export function writeCell(cell: Cell, column: ColumnInfo, texts: Texts): string {
  if (cell === null) return "NULL";
  const shape = shapeOf(column.type);
  if (shape === "date") return texts.date(cell);
  if (!isNumber(shape) || isName(column)) return cell;
  if (column.type.toUpperCase() === "DOUBLE") {
    const value = Number(cell);
    return Number.isFinite(value) && Math.abs(value) < 1e15 ? texts.rounded(value) : cell;
  }
  const [, sign = "", whole = "", part = ""] = /^(-?)(\d+)(?:\.(\d+))?$/.exec(cell) ?? [];
  if (!whole) return cell;
  // BigInt keeps all 38 digits of a decimal.
  const written = sign + BigInt(whole).toLocaleString(texts.language);
  return part ? written + (texts.language === "tr" ? "," : ".") + part : written;
}
