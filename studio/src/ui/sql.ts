export interface Token {
  text: string;
  is: "plain" | "word" | "value";
}

const words =
  "select|distinct|all|as|from|join|inner|left|right|full|outer|cross|on|using|where|and|or|not|in|exists|between|like|is|null|case|when|then|else|end|cast|extract|interval|date|timestamp|group|by|having|order|asc|desc|nulls|first|last|limit|offset|union|with|create|table|copy|true|false|count|sum|avg|min|max";
const pattern = new RegExp(`('(?:[^']|'')*'|--.*$|\\b(?:${words})\\b|\\b\\d+(?:\\.\\d+)?\\b)`, "gi");

/** The parts of one line of SQL for a text that cannot be edited. The editor has a real parser for this. */
export function tokens(line: string): Token[] {
  return line
    .split(pattern)
    .filter((text) => text !== "")
    .map((text) => ({
      text,
      is: /^['\d]/.test(text) ? "value" : new RegExp(`^(?:${words})$`, "i").test(text) ? "word" : "plain",
    }));
}
