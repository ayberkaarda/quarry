/** The word that needs the fewest changes, if it is close enough to be meant. */
export function closestTo(word: string, words: readonly string[]): string | null {
  let best: string | null = null;
  let least = Math.max(1, Math.floor(word.length / 2));
  for (const other of words) {
    const changes = distance(word.toLowerCase(), other.toLowerCase(), least);
    if (changes <= least && (best === null || changes < least)) {
      best = other;
      least = changes;
    }
  }
  return best;
}

/** How many letters have to be added, taken away or replaced. Stops counting above `most`. */
function distance(one: string, other: string, most: number): number {
  if (Math.abs(one.length - other.length) > most) return most + 1;
  let above = Array.from({ length: other.length + 1 }, (_, index) => index);
  for (let row = 1; row <= one.length; row += 1) {
    const line = [row];
    for (let column = 1; column <= other.length; column += 1) {
      const same = one[row - 1] === other[column - 1] ? 0 : 1;
      line.push(Math.min((above[column] ?? 0) + 1, (line[column - 1] ?? 0) + 1, (above[column - 1] ?? 0) + same));
    }
    above = line;
  }
  return above.at(-1) ?? 0;
}
