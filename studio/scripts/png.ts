// Makes small PNG files of screenshots: with a palette, and several of them as one animation.
// https://www.w3.org/TR/png-3/
import { crc32, deflateSync, inflateSync } from "node:zlib";

export interface Frame {
  png: Buffer;
  /** For how many milliseconds it is shown. */
  time: number;
}

interface Picture {
  width: number;
  height: number;
  /** One number for each pixel: red, green and blue. */
  pixels: Uint32Array;
}

const signature = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

/** Reads what a browser writes: eight bits for each colour, and rows from the top to the bottom. */
function read(png: Buffer): Picture {
  const data: Buffer[] = [];
  let [width, height, channels] = [0, 0, 3];
  for (let at = signature.length; at < png.length; at += 12 + png.readUInt32BE(at)) {
    const name = png.toString("latin1", at + 4, at + 8);
    const body = png.subarray(at + 8, at + 8 + png.readUInt32BE(at));
    if (name === "IHDR") {
      [width, height] = [body.readUInt32BE(0), body.readUInt32BE(4)];
      const [bits, colour, , , interlaced] = body.subarray(8);
      if (bits !== 8 || (colour !== 2 && colour !== 6) || interlaced !== 0) throw new Error("not a picture of the browser");
      channels = colour === 6 ? 4 : 3;
    } else if (name === "IDAT") data.push(body);
  }
  const raw = inflateSync(Buffer.concat(data));
  const line = width * channels;
  const pixels = new Uint32Array(width * height);
  let above = new Uint8Array(line);
  for (let y = 0; y < height; y += 1) {
    const filter = raw[y * (line + 1)] ?? 0;
    const row = new Uint8Array(raw.subarray(y * (line + 1) + 1, (y + 1) * (line + 1)));
    for (let x = 0; x < line; x += 1) {
      const left = row[x - channels] ?? 0;
      const up = above[x] ?? 0;
      const corner = above[x - channels] ?? 0;
      let guess = 0;
      if (filter === 1) guess = left;
      else if (filter === 2) guess = up;
      else if (filter === 3) guess = (left + up) >> 1;
      else if (filter === 4) {
        const [a, b, c] = [Math.abs(up - corner), Math.abs(left - corner), Math.abs(left + up - 2 * corner)];
        guess = a <= b && a <= c ? left : b <= c ? up : corner;
      }
      row[x] = (row[x] ?? 0) + guess;
    }
    for (let x = 0; x < width; x += 1) {
      const at = x * channels;
      pixels[y * width + x] = ((row[at] ?? 0) << 16) | ((row[at + 1] ?? 0) << 8) | (row[at + 2] ?? 0);
    }
    above = row;
  }
  return { width, height, pixels };
}

const split = (colour: number) => [colour >> 16, (colour >> 8) & 255, colour & 255] as const;

/** The 256 colours that come most often. The others, which are only on the edges of letters, become the nearest one. */
function paletteOf(pictures: Picture[]): { colours: number[]; indexOf: (colour: number) => number } {
  const counts = new Map<number, number>();
  for (const { pixels } of pictures) for (const colour of pixels) counts.set(colour, (counts.get(colour) ?? 0) + 1);
  const colours = [...counts]
    .sort((one, other) => other[1] - one[1])
    .slice(0, 256)
    .map(([colour]) => colour);
  const known = new Map(colours.map((colour, index) => [colour, index]));
  const indexOf = (colour: number) => {
    const same = known.get(colour);
    if (same !== undefined) return same;
    const [red, green, blue] = split(colour);
    let [best, least] = [0, Infinity];
    for (const [index, one] of colours.entries()) {
      const [r, g, b] = split(one);
      const far = (r - red) ** 2 + (g - green) ** 2 + (b - blue) ** 2;
      if (far < least) [best, least] = [index, far];
    }
    known.set(colour, best);
    return best;
  };
  return { colours, indexOf };
}

const number = (value: number, bytes = 4) => {
  const buffer = Buffer.alloc(bytes);
  buffer.writeUIntBE(value, 0, bytes);
  return buffer;
};

const chunk = (name: string, ...content: Buffer[]) => {
  const named = Buffer.concat([Buffer.from(name, "latin1"), ...content]);
  return Buffer.concat([number(named.length - 4), named, number(crc32(named))]);
};

/** The rectangle that differs from the picture before. */
function changed({ width, height, pixels }: Picture, before: Picture | undefined) {
  if (!before) return { x: 0, y: 0, width, height };
  let [left, top, right, bottom] = [width, height, 0, 0];
  for (let index = 0; index < pixels.length; index += 1) {
    if (pixels[index] === before.pixels[index]) continue;
    const [x, y] = [index % width, Math.floor(index / width)];
    [left, top, right, bottom] = [Math.min(left, x), Math.min(top, y), Math.max(right, x + 1), Math.max(bottom, y + 1)];
  }
  return right > left ? { x: left, y: top, width: right - left, height: bottom - top } : { x: 0, y: 0, width: 1, height: 1 };
}

/** One picture, or an animation without an end. */
export function pack(frames: Frame[]): Buffer {
  const pictures = frames.map(({ png }) => read(png));
  const [first] = pictures;
  if (!first) throw new Error("there is no picture");
  const { colours, indexOf } = paletteOf(pictures);
  const moves = frames.length > 1;
  const chunks = [
    chunk("IHDR", number(first.width), number(first.height), Buffer.from([8, 3, 0, 0, 0])),
    chunk("PLTE", Buffer.from(colours.flatMap(split))),
  ];
  if (moves) chunks.push(chunk("acTL", number(frames.length), number(0)));
  let order = 0;
  for (const [index, picture] of pictures.entries()) {
    const part = changed(picture, pictures[index - 1]);
    if (moves) {
      const place = [part.width, part.height, part.x, part.y].map((value) => number(value));
      chunks.push(chunk("fcTL", number(order), ...place, number(frames[index]?.time ?? 0, 2), number(1000, 2), number(0, 2)));
      order += 1;
    }
    const rows = Buffer.alloc((part.width + 1) * part.height);
    for (let y = 0; y < part.height; y += 1)
      for (let x = 0; x < part.width; x += 1)
        rows[y * (part.width + 1) + x + 1] = indexOf(picture.pixels[(part.y + y) * picture.width + part.x + x] ?? 0);
    const data = deflateSync(rows, { level: 9, memLevel: 9 });
    if (index === 0) chunks.push(chunk("IDAT", data));
    else {
      chunks.push(chunk("fdAT", number(order), data));
      order += 1;
    }
  }
  return Buffer.concat([signature, ...chunks, chunk("IEND")]);
}
