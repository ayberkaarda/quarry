import en from "./en.json" with { type: "json" };
import tr from "./tr.json" with { type: "json" };

export type Key = keyof typeof en;
export type Language = "en" | "tr";
/** Numbers are written the way the language does it. */
export type Values = Record<string, string | number>;

export const texts: Record<Language, Record<Key, string>> = { en, tr };

/** The language that was chosen before, or else the one of the browser. */
export function initialLanguage(stored: string | null, preferred: string): Language {
  if (stored === "en" || stored === "tr") return stored;
  return preferred.toLowerCase().startsWith("tr") ? "tr" : "en";
}

/** Between a number and its unit. */
const noBreak = "\u00a0";

export type Texts = ReturnType<typeof createTexts>;

/** Everything that depends on the language. */
export function createTexts(language: Language) {
  const all = texts[language];
  const scientific = new Intl.NumberFormat(language, { notation: "scientific", maximumFractionDigits: 1 });
  /** Nobody counts the digits of 1E300, and it has no room. */
  const short = (format: Intl.NumberFormat) => ({
    format: (value: number) => (Math.abs(value) < 1e15 ? format : scientific).format(value),
  });
  const whole = short(new Intl.NumberFormat(language, { maximumFractionDigits: 0 }));
  const plain = new Intl.NumberFormat(language, { maximumFractionDigits: 0, useGrouping: false });
  const fixed = [0, 1, 2].map(
    (digits) => short(new Intl.NumberFormat(language, { minimumFractionDigits: digits, maximumFractionDigits: digits })),
  );
  const loose = short(new Intl.NumberFormat(language, { maximumFractionDigits: 2 }));
  const significant = new Intl.NumberFormat(language, { maximumSignificantDigits: 3 });
  const share = new Intl.NumberFormat(language, {
    style: "percent",
    minimumFractionDigits: 1,
    maximumFractionDigits: 1,
  });
  const wholeShare = new Intl.NumberFormat(language, { style: "percent", maximumFractionDigits: 0 });
  const list = new Intl.ListFormat(language === "en" ? "en-GB" : language, { type: "conjunction" });
  const day = new Intl.DateTimeFormat(language, { dateStyle: "medium", timeZone: "UTC" });
  const digits = (value: number, count: 0 | 1 | 2) => fixed[count]?.format(value) ?? whole.format(value);

  const textFor = (key: Key, values: Values) => {
    const single = `${key}.one`;
    return values["n"] === 1 && single in all ? all[single as Key] : all[key];
  };
  const fill = (text: string, values: Values) =>
    text.replace(/\{(\w+)(?:\|([^{}|]*)\|([^{}|]*))?\}/g, (place, name: string, one?: string, many?: string) => {
      const value = values[name];
      if (value === undefined) return place;
      if (one !== undefined && many !== undefined) return value === 1 || value === "1" ? one : many;
      return typeof value === "number" ? whole.format(value) : value;
    });

  /**
   * A text of the language. If `n` is 1 and there is a text for one, it is used. In a text with several numbers,
   * `{came|row|rows}` is the word that fits to the number `came`.
   */
  const t = (key: Key, values: Values = {}): string => fill(textFor(key, values), values);

  /** The same in small letters for the middle of a sentence. Names in the values stay as they are. */
  const small = (key: Key, values: Values = {}): string => fill(textFor(key, values).toLocaleLowerCase(language), values);

  function milliseconds(value: number): string {
    // The clock of a browser has steps of 0.1 ms, so a short step can take no time at all.
    if (value === 0) return `<${digits(0.1, 1)}`;
    if (value > 0 && value < 0.01) return `<${digits(0.01, 2)}`;
    return digits(value, value < 1000 ? 2 : 0);
  }

  return {
    language,
    t,
    small,
    /** 1,212,666 */
    count: (value: number) => whole.format(value),
    /** 2026, for numbers that are names. */
    name: (value: number) => plain.format(value),
    /** 17.75 without the unit. */
    milliseconds,
    /** 17.75 ms */
    time: (value: number) => `${milliseconds(value)}${noBreak}ms`,
    /** 50.5% */
    percent: (value: number) => {
      if (value > 0 && value < 0.001) return t("number.under", { value: share.format(0.001) });
      return share.format(value);
    },
    wholePercent: (value: number) => wholeShare.format(value),
    /** 19.5× */
    factor: (value: number) => `${value < 100 ? digits(value, 1) : whole.format(value)}×`,
    /** At most two decimals. */
    decimal: (value: number) =>
      value !== 0 && Math.abs(value) < 0.1 ? significant.format(value) : loose.format(value),
    /** A value of a column, with the same number of decimals as the ones below it. */
    rounded: (value: number) => {
      if (Number.isInteger(value)) return whole.format(value);
      return Math.abs(value) < 0.1 ? significant.format(value) : digits(value, 2);
    },
    bytes: (value: number) => {
      if (value === 0) return `0${noBreak}KB`;
      if (value < 1024) return `<1${noBreak}KB`;
      const kilobytes = value / 1024;
      if (kilobytes < 10) return `${digits(kilobytes, 1)}${noBreak}KB`;
      if (kilobytes < 1024) return `${whole.format(kilobytes)}${noBreak}KB`;
      const megabytes = kilobytes / 1024;
      return `${digits(megabytes, megabytes < 10 ? 2 : megabytes < 100 ? 1 : 0)}${noBreak}MB`;
    },
    list: (parts: string[]) => list.format(parts),
    /** A day as 2026-06-04 in the words of the language. Anything else stays as it is. */
    date: (text: string) => {
      const [, year, month, date, time] = /^(\d{4})-(\d\d)-(\d\d)(?:[ T](.+))?$/.exec(text) ?? [];
      if (!year || !month || !date) return text;
      const at = new Date(0);
      // Date.UTC would take the years up to 99 for those of the last century.
      at.setUTCFullYear(Number(year), Number(month) - 1, Number(date));
      const written = day.formatToParts(at).map((part) => (part.type === "year" ? year : part.value)).join("");
      return time ? `${written} ${time}` : written;
    },
  };
}
