/** The colours with what they are for. style.css has the same values, and a test compares them. */
export const colours = {
  white: "#ffffff",
  ink: "#111111",
  vermilion: "#ff4a1c",
  flow: "#a3a39d",
  pane: "#f2f2ef",
  selected: "#ecece8",
  second: "#4a4a46",
  quiet: "#5a5a55",
  thin: "#77776f",
  rule: "#dcdcd8",
  literal: "#a5300c",
  focus: "#0b57d0",
} as const;

export type Colour = keyof typeof colours;

function luminance(colour: string): number {
  const part = (begin: number) => {
    const value = parseInt(colour.slice(begin, begin + 2), 16) / 255;
    return value <= 0.04045 ? value / 12.92 : ((value + 0.055) / 1.055) ** 2.4;
  };
  return 0.2126 * part(1) + 0.7152 * part(3) + 0.0722 * part(5);
}

/** The contrast of two colours as WCAG defines it, from 1 to 21. */
export function contrast(one: string, other: string): number {
  const [low = 0, high = 0] = [luminance(one), luminance(other)].sort((a, b) => a - b);
  return (high + 0.05) / (low + 0.05);
}

/** White or ink, whichever is easier to read on it. */
export function textOn(colour: string): string {
  return contrast(colours.white, colour) > contrast(colours.ink, colour) ? colours.white : colours.ink;
}
