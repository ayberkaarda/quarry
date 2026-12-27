// The engine counts bytes of UTF-8, and JavaScript counts UTF-16 units.

/** Gives the UTF-16 index for every byte position in a text. Positions inside of a character are its begin. */
export function utf16Index(text: string): (byte: number) => number {
  const bytes = new TextEncoder().encode(text).length;
  if (bytes === text.length) return (byte) => Math.min(byte, bytes);
  const indices = new Uint32Array(bytes + 1);
  let byte = 0;
  let index = 0;
  for (const character of text) {
    const code = character.codePointAt(0) ?? 0;
    const size = code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
    indices.fill(index, byte, byte + size);
    byte += size;
    index += character.length;
  }
  indices[bytes] = text.length;
  return (at) => indices[Math.min(at, bytes)] ?? text.length;
}

interface Place {
  begin: number;
  end: number;
  line: number;
}

const isPlace = (value: object): value is Place => "begin" in value && "end" in value && "line" in value;

/** Changes every place inside of a value that was read from JSON, so that it counts UTF-16 units of the text. */
export function countInUtf16(value: unknown, text: string): void {
  const index = utf16Index(text);
  const visit = (part: unknown): void => {
    if (typeof part !== "object" || part === null) return;
    if (isPlace(part)) {
      part.begin = index(part.begin);
      part.end = index(part.end);
      return;
    }
    for (const inner of Object.values(part)) visit(inner);
  };
  visit(value);
}
