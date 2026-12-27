import type { EngineError } from "../engine/api.ts";
import type { Key, Texts } from "./index.ts";

/**
 * The engine writes its messages in English. The common ones are known here and are translated with the names that they
 * contain. All others stay as they are and are marked as English.
 */
const known: [RegExp, Key][] = [
  [/^there is no column (?<name>.+?)(?:, because there is no FROM)?$/, "message.column"],
  [/^there is no table (?<name>.+?)(?: in this query)?$/, "message.table"],
  [/^there is no function (?<name>.+)$/, "message.function"],
  [/^(?<name>.+) can mean more than one column$/, "message.ambiguous"],
  [/^expected (?<wanted>.+), found the end of the query$/, "message.end"],
  [/^expected (?<wanted>[A-Z ]+), found (?<found>.+)$/, "message.expected"],
  [/^(?<name>[A-Z][A-Z ]*) is not supported$/, "message.unsupported"],
  [/^more than (?<limit>\d+) levels of nesting$/, "message.deep"],
  [/^the result has more than (?<limit>\d+) rows and was stopped$/, "message.large"],
  [/^(?<sum>.+) does not fit in (?<type>.+)$/, "message.overflow"],
  [/^division by zero: (?<sum>.+)$/, "message.zero"],
  [/^(?<name>.+) has many values for each group$/, "message.group"],
  [/^a subquery that is used as a value gave more than one row$/, "message.subquery"],
  [/^the query has (?<bytes>\d+) bytes, the limit is (?<limit>\d+)$/, "message.long"],
  [/^'(?<value>.*)' cannot be read as (?<type>[^:]+)(?:: .+)?$/, "message.conversion"],
  [
    /^the checksum is wrong: table (?<table>.+), column (?<column>.+), row group (?<group>\d+) of (?<all>\d+)$/,
    "message.checksum",
  ],
  [/^table (?<name>.+) created with (?<n>\d+) rows$/, "message.createdWith"],
  [/^table (?<name>.+) created$/, "message.created"],
  [/^table (?<name>.+) dropped$/, "message.dropped"],
  [/^table (?<name>.+) did not exist$/, "message.notDropped"],
  [/^(?<n>\d+) rows loaded into (?<name>.+)$/, "message.loaded"],
  [/^the query is empty$/, "message.empty"],
  [/^did you mean (?<name>.+)\?$/, "hint.closest"],
  [/^the columns are (?<names>.+)$/, "hint.columns"],
  [/^window functions are not available$/, "hint.window"],
  [/^cast one side to (?<type>\w+)$/, "hint.cast"],
  [/^use LIMIT, or write the result to a table with CREATE TABLE AS$/, "hint.limit"],
  [/^use an aggregate function, or LIMIT 1$/, "hint.one"],
  [/^nullif\(value, 0\) turns a zero into NULL$/, "hint.zero"],
  [/^write (?<one>\S+) or (?<other>\S+)$/, "hint.write"],
  [/^add (?<name>\S+) to GROUP BY, or use an aggregate function like (?<call>.+)$/, "hint.group"],
];

export interface Message {
  text: string;
  /** "en" if there is no translation. */
  language: "en" | undefined;
}

export function translateMessage(message: string, texts: Texts): Message {
  for (const [pattern, key] of known) {
    const match = pattern.exec(message);
    if (!match) continue;
    const { bytes, limit, n, ...others } = match.groups ?? {};
    const numbers = {
      ...(bytes && { bytes: Number(bytes) }),
      ...(limit && { limit: Number(limit) }),
      ...(n && { n: Number(n) }),
    };
    return { text: texts.t(key, { ...others, ...numbers }), language: undefined };
  }
  const text = message.charAt(0).toUpperCase() + message.slice(1);
  return { text, language: texts.language === "en" ? undefined : "en" };
}

export const kindOf = ({ code }: EngineError): Key => `error.${code.replaceAll(" ", "")}` as Key;

/** Why a row of a CSV file does not fit. */
const reasons: [RegExp, Key][] = [
  [/^this is no number$/, "reason.number"],
  [/^there is a space inside the number$/, "reason.space"],
  [/^this is neither true nor false$/, "reason.boolean"],
  [/^this is no date$/, "reason.date"],
  [/^(?<month>[A-Z][a-z]+) has (?<days>\d+) days$/, "reason.days"],
  [/^(?<n>\d+) fields? found$/, "reason.fields"],
];

export function translateReason(reason: string, texts: Texts): Message {
  if (texts.language === "en") return { text: reason, language: undefined };
  for (const [pattern, key] of reasons) {
    const match = pattern.exec(reason);
    if (!match) continue;
    const { month, ...others } = match.groups ?? {};
    const date = month ? new Date(`${month} 1, 2024`) : null;
    const written = date && new Intl.DateTimeFormat(texts.language, { month: "long" }).format(date);
    return { text: texts.t(key, { ...others, ...(written && { month: written }) }), language: undefined };
  }
  return { text: reason, language: "en" };
}

const encodings: Record<string, Key> = {
  plain: "encoding.plain",
  constant: "encoding.constant",
  "run length": "encoding.runs",
  "frame of reference": "encoding.reference",
  dictionary: "encoding.dictionary",
};

/** The name of one encoding, or of several ones with commas between them. */
export function encodingName(name: string, texts: Texts): string {
  return name
    .split(", ")
    .map((one) => (encodings[one] ? texts.t(encodings[one]) : one))
    .join(", ");
}

/** Why a column is stored the way it is: what the others would have taken. */
export function translateChoice(reason: string, texts: Texts): Message {
  const sizes = /^expected bytes: ([^;]+)/.exec(reason)?.[1]?.split(", ") ?? [];
  const ways = sizes.map((size) => /^(?<name>.+) (?<bytes>\d+)$/.exec(size)?.groups);
  const [, next] = ways;
  if (!next?.["name"]) return translateReason(reason, texts);
  const values = { n: ways.length, name: encodingName(next["name"], texts), bytes: texts.bytes(Number(next["bytes"])) };
  return { text: texts.t("reason.smallest", values), language: undefined };
}
