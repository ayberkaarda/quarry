import { useTexts } from "../i18n/context.tsx";
import type { Key } from "../i18n/index.ts";
import { translateMessage } from "../i18n/messages.ts";
import { Words } from "./Failure.tsx";

interface Example {
  id: "window" | "syntax" | "deep" | "long" | "large" | "overflow" | "damaged";
  kind: Key;
  /** The line in the query. */
  line?: number;
  before?: string;
  /** What is marked. */
  part: string;
  after?: string;
  /** What the engine says. */
  message: string;
}

const examples: Example[] = [
  {
    id: "window",
    kind: "error.unsupported",
    line: 6,
    before: "sum(p.seconds) ",
    part: "OVER",
    after: " (PARTITION BY k.instrument)",
    message: "OVER is not supported",
  },
  {
    id: "syntax",
    kind: "error.syntax",
    line: 14,
    before: "GROUP ",
    part: "k",
    after: ".instrument",
    message: "expected BY, found K",
  },
  {
    id: "deep",
    kind: "errors.deep",
    line: 11,
    before: "WHERE ",
    part: "((((((((((((((((((",
    after: " …",
    message: "more than 100 levels of nesting",
  },
  {
    id: "long",
    kind: "errors.long",
    part: "1310720",
    message: "the query has 1310720 bytes, the limit is 1048576",
  },
  {
    id: "large",
    kind: "errors.large",
    line: 16,
    before: "LIMIT ",
    part: "5000000",
    message: "the result has more than 1000000 rows and was stopped",
  },
  {
    id: "overflow",
    kind: "error.overflow",
    line: 3,
    before: "sum(",
    part: "p.seconds * 2147483647",
    after: ")",
    message: "412 * 2147483647 does not fit in INTEGER",
  },
  {
    id: "damaged",
    kind: "error.damaged",
    part: "airplay.qry",
    message: "the checksum is wrong: table plays, column seconds, row group 17 of 40",
  },
];

/** The messages of the engine in one place: what, where, and the way out. */
export function ErrorsView() {
  const texts = useTexts();
  const { t } = texts;
  return (
    <main className="px-6 pt-5 pb-10 max-wide:px-4">
      <div className="flex flex-wrap items-baseline gap-x-6 gap-y-1 border-b-2 border-ink pb-4">
        <h1>{t("errors.title")}</h1>
        <p className="text-second">{t("errors.text")}</p>
      </div>
      <dl>
        {examples.map(({ id, kind, line, before, part, after, message }) => (
          <div
            key={id}
            className="grid gap-x-6 gap-y-2.5 border-b border-rule py-3.5 wide:grid-cols-[157px_minmax(0,421px)_minmax(0,1fr)]"
          >
            <dt className="display text-xl leading-7 font-bold">{t(kind)}</dt>
            <dd className="min-w-0 self-start">
              <div
                className="mono overflow-x-auto bg-pane px-3 py-2.5 text-[13.5px] leading-6 whitespace-pre"
                tabIndex={0}
                role="group"
                aria-label={t("errors.place")}
              >
              {line !== undefined && <span className="mr-3 text-second">{line}</span>}
              {before}
              <mark className="border-b-3 border-ink bg-vermilion py-0.5 font-semibold text-ink">
                {id === "long" ? t("errors.bytes", { n: Number(part) }) : part}
              </mark>
              {after}
              </div>
            </dd>
            <dd>
              <p className="text-[17px] leading-6 font-semibold">
                <Words message={translateMessage(message, texts)} />.
              </p>
              <p className="text-second">{t(`errors.${id}.do`)}</p>
            </dd>
          </div>
        ))}
      </dl>
      <p className="mt-5 text-sm">
        <a href="#/marks" className="inline-block py-1">
          {t("nav.marks")}
        </a>
      </p>
    </main>
  );
}
