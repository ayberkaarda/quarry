import { useRef, type ReactNode } from "react";
import type { BadRow, ColumnStorage, CsvDraft, EngineError } from "../engine/api.ts";
import { useTexts } from "../i18n/context.tsx";
import type { Key, Texts } from "../i18n/index.ts";
import { encodingName, translateChoice, translateMessage, translateReason } from "../i18n/messages.ts";
import { capital, word } from "../plan/words.ts";
import type { CsvFlow } from "../state/csv.ts";
import { useStudio, useStudioState } from "../state/context.tsx";
import { Facts } from "../ui/parts.tsx";
import { isNumber, shapeOf } from "../ui/values.ts";
import { Words } from "./Failure.tsx";

const types = ["BOOLEAN", "INTEGER", "BIGINT", "DECIMAL(18,2)", "DOUBLE", "DATE", "TIMESTAMP", "VARCHAR"];

function typeHint(type: string): Key {
  const name = type.replace(/\(.*$/, "").toUpperCase();
  const hints: Record<string, Key> = {
    BOOLEAN: "type.boolean",
    INTEGER: "type.integer",
    BIGINT: "type.bigint",
    DECIMAL: "type.decimal",
    DOUBLE: "type.double",
    DATE: "type.date",
    TIMESTAMP: "type.timestamp",
  };
  return hints[name] ?? "type.varchar";
}

/** A CSV file on its way to a table. */
export function CsvView() {
  const { csv } = useStudioState();
  if (!csv) return <Choose />;
  switch (csv.is) {
    case "reading":
      return <Reading flow={csv} />;
    case "types":
      return <Types flow={csv} />;
    case "bad":
      return <Bad flow={csv} />;
    case "loaded":
      return <Loaded flow={csv} />;
    case "failed":
      return <Choose failed={csv} />;
  }
}

function Page({ left, right }: { left: ReactNode; right: ReactNode }) {
  return (
    <main className="grid min-h-0 flex-1 wide:grid-cols-[clamp(400px,30.84vw,560px)_minmax(0,1fr)]">
      <div className="min-w-0 bg-pane px-6 pt-6 pb-6 max-wide:px-4 wide:overflow-y-auto">{left}</div>
      <div className="min-w-0 px-6 pt-6 pb-8 max-wide:px-4 wide:overflow-y-auto">{right}</div>
    </main>
  );
}

const head = "text-[40px] leading-[42px] break-words";

/** The field for a file, which only the button of the page opens. */
export function CsvInput({ children, className }: { children: ReactNode; className: string }) {
  const studio = useStudio();
  const { tables } = useStudioState();
  const { t } = useTexts();
  const input = useRef<HTMLInputElement>(null);
  const ready = tables !== null;
  return (
    <>
      <button
        type="button"
        className={className}
        aria-disabled={!ready}
        onClick={() => {
          if (ready) input.current?.click();
        }}
      >
        {children}
      </button>
      <input
        ref={input}
        type="file"
        accept=".csv,.tsv,.txt,text/csv"
        aria-label={t("csv.file")}
        tabIndex={-1}
        className="sr-only"
        onChange={(event) => {
          const [file] = event.target.files ?? [];
          event.target.value = "";
          if (!file) return;
          location.hash = "#/csv";
          void studio.csv.open(file);
        }}
      />
    </>
  );
}

function Choose({ failed }: { failed?: Extract<CsvFlow, { is: "failed" }> }) {
  const texts = useTexts();
  const { t } = texts;
  return (
    <Page
      left={
        <>
          <h1 className={head}>{t(failed ? "csv.failed" : "csv.choose")}</h1>
          <p className="mt-2">{t("csv.here")}</p>
          <div className="mt-6">
            <CsvInput className="button button-main">{t("csv.pick")}</CsvInput>
          </div>
        </>
      }
      right={
        failed ? (
          <div role="alert">
            <h2>{failed.fileName}</h2>
            <p className="mt-2">
              <Words message={translateMessage(failed.error.message, texts)} />
            </p>
          </div>
        ) : (
          <div className="flex min-h-[260px] items-center justify-center border-2 border-dashed border-thin p-8 text-center text-pretty wide:h-full wide:max-h-[420px]">
            {t("csv.drop")}
          </div>
        )
      }
    />
  );
}

function Reading({ flow }: { flow: Extract<CsvFlow, { is: "reading" }> }) {
  const studio = useStudio();
  const { t } = useTexts();
  return (
    <Page
      left={
        <>
          <h1 className={head}>{flow.fileName}</h1>
          <p className="mt-2 mb-6">{t("csv.here")}</p>
          <Bar share={flow.share} label={t("csv.reading")} />
          <button type="button" className="button mt-6" onClick={() => void studio.csv.close()}>
            {t("csv.cancel")}
          </button>
        </>
      }
      right={null}
    />
  );
}

function Bar({ share, label }: { share: number; label: string }) {
  const { wholePercent } = useTexts();
  return (
    <div>
      <div className="mb-1.5 flex justify-between text-sm font-semibold">
        <span>{label}</span>
        <span className="mono">{wholePercent(share)}</span>
      </div>
      <div
        role="progressbar"
        aria-label={label}
        aria-valuenow={Math.round(share * 100)}
        aria-valuemin={0}
        aria-valuemax={100}
        className="h-6 border border-ink bg-white"
      >
        <div className="h-full origin-left bg-ink" style={{ transform: `scaleX(${share})` }} />
      </div>
    </div>
  );
}

function Problem({ error }: { error: EngineError | null }) {
  const texts = useTexts();
  if (!error) return null;
  return (
    <p role="alert" className="mt-4 border-2 border-dashed border-ink px-3 py-2 text-sm">
      <Words message={translateMessage(error.message, texts)} />
    </p>
  );
}

const separators: Record<string, Key> = { ",": "csv.comma", ";": "csv.semicolon", "\t": "csv.tab", "|": "csv.pipe" };

/** The first look at the file: the guessed types can be changed. */
function Types({ flow }: { flow: Extract<CsvFlow, { is: "types" }> }) {
  const studio = useStudio();
  const texts = useTexts();
  const { t, bytes, count } = texts;
  const { draft, columns, table, checking } = flow;
  const busy = checking !== null;
  const select = "plain mono bg-transparent text-right text-sm";
  return (
    <Page
      left={
        <>
          <h1 className={head}>{draft.fileName}</h1>
          <p className="mt-2 mb-4.5">{t("csv.here")}</p>
          <div className="border-t-2 border-ink">
            <Facts
              facts={[
                [t("csv.size"), bytes(draft.bytes)],
                [t("csv.sampled"), count(draft.sampledRecords)],
              ]}
            />
            <label className="flex items-center justify-between gap-4 border-b border-rule py-0.5">
              {t("csv.separator")}
              <select
                className={select}
                value={draft.delimiter}
                disabled={busy}
                onChange={(event) => void studio.csv.reinspect({ delimiter: event.target.value, header: draft.header })}
              >
                {[...new Set([...Object.keys(separators), draft.delimiter])].map((sign) => (
                  <option key={sign} value={sign}>
                    {separators[sign] ? t(separators[sign]) : sign}
                  </option>
                ))}
              </select>
            </label>
            <label className="flex items-center justify-between gap-4 border-b border-rule py-0.5">
              {t("csv.first")}
              <select
                className={select}
                value={String(draft.header)}
                disabled={busy}
                onChange={(event) =>
                  void studio.csv.reinspect({ delimiter: draft.delimiter, header: event.target.value === "true" })
                }
              >
                <option value="true">{t("csv.names")}</option>
                <option value="false">{t("csv.data")}</option>
              </select>
            </label>
          </div>
          <label className="mt-5 block font-semibold">
            {t("csv.table")}
            <input
              className="field mono mt-1.5 block w-full font-normal"
              value={table}
              spellCheck={false}
              autoComplete="off"
              readOnly={busy}
              aria-describedby="table-note"
              onChange={(event) => {
                studio.csv.setTable(event.target.value);
              }}
            />
          </label>
          <p id="table-note" className="mt-2 text-sm text-second">
            {t("csv.tableNote")}
          </p>
          {busy ? (
            <div className="mt-8">
              <Bar share={checking} label={t("csv.checking")} />
            </div>
          ) : (
            <Problem error={flow.error} />
          )}
          <div className="mt-8 flex flex-wrap gap-3">
            {!busy && (
              <button
                type="button"
                className="button button-main"
                aria-disabled={table.trim() === ""}
                onClick={() => {
                  if (table.trim() !== "") void studio.csv.load();
                }}
              >
                {t("csv.load")}
              </button>
            )}
            <button type="button" className="button" onClick={() => void leave(studio)}>
              {t("csv.cancel")}
            </button>
          </div>
        </>
      }
      right={
        <>
          <h2 className="text-[28px] leading-[30px]">
            {t("csv.types", { count: capital(word(columns.length, texts), texts), n: columns.length, sampled: draft.sampledRecords })}
          </h2>
          <p className="mt-2 text-pretty">{t("csv.typesNote")}</p>
          <div className="mt-4.5 overflow-x-auto border-t-2 border-ink pt-1 pb-1" role="region" aria-label={t("csv.preview")} tabIndex={0}>
            <Preview draft={draft} flow={flow} />
          </div>
          <p className="mt-3 text-sm text-second">{t("csv.previewNote", { n: Math.min(6, draft.preview.length) })}</p>
        </>
      }
    />
  );
}

async function leave(studio: ReturnType<typeof useStudio>): Promise<void> {
  location.hash = "#/studio";
  await studio.csv.close();
}

function Preview({ draft, flow }: { draft: CsvDraft; flow: Extract<CsvFlow, { is: "types" }> }) {
  const studio = useStudio();
  const { t } = useTexts();
  const { columns, checking } = flow;
  return (
    <table className="w-full min-w-max">
      <thead>
        <tr>
          {columns.map((column, index) => (
            <th key={index} scope="col" className="min-w-[114px] py-2 pr-3 align-top last:pr-0">
              <span className="mono block max-w-[176px] truncate text-sm font-semibold" title={column.name}>
                {column.name}
              </span>
              <select
                className="field mt-2 h-10 w-full text-sm"
                aria-label={t("csv.typeOf", { name: column.name })}
                value={column.type}
                disabled={checking !== null}
                onChange={(event) => {
                  studio.csv.setType(index, event.target.value);
                }}
              >
                {[...new Set([draft.columns[index]?.type ?? column.type, ...types])].map((type) => (
                  <option key={type}>{type}</option>
                ))}
              </select>
              <span className="mt-2 block max-w-[118px] text-[13px] leading-[18px] font-normal whitespace-normal text-second">
                {t(typeHint(column.type))}
              </span>
            </th>
          ))}
        </tr>
      </thead>
      <tbody>
        {draft.preview.slice(0, 6).map((record, row) => (
          <tr key={row}>
            {columns.map((column, index) => {
              const cell = record[index] ?? null;
              return (
                <td
                  key={index}
                  title={cell ?? undefined}
                  className={`mono h-[42px] max-w-[178px] truncate border-t border-rule pr-6 text-[13.5px] last:pr-0 ${isNumber(shapeOf(column.type)) ? "text-right" : ""} ${cell === null ? "text-second italic" : ""}`}
                >
                  {cell === null ? t("csv.empty") : cell.replaceAll(/\r?\n/g, " ↵ ")}
                </td>
              );
            })}
          </tr>
        ))}
      </tbody>
    </table>
  );
}

/** Rows that do not fit: where they are, what is wrong with them, and what to do. */
function Bad({ flow }: { flow: Extract<CsvFlow, { is: "bad" }> }) {
  const studio = useStudio();
  const { t, count } = useTexts();
  const { check, draft } = flow;
  const all = check.goodRows + check.badRows;
  return (
    <Page
      left={
        <>
          <h1 className={head}>{t("bad.title", { n: check.badRows, all })}</h1>
          <p className="mt-2 mb-4.5 text-pretty">{t("bad.text", { n: check.badRows })}</p>
          <div className="border-t-2 border-ink">
            <Facts
              facts={[
                [t("bad.good"), count(check.goodRows)],
                [t("bad.bad"), count(check.badRows)],
                [t("bad.lines"), count(check.lines)],
              ]}
            />
          </div>
          <Problem error={flow.error} />
          <div className="mt-5.5 flex flex-col items-start gap-3">
            {check.goodRows > 0 && (
              <button type="button" className="button button-main" onClick={() => void studio.csv.loadGood()}>
                {t("bad.load", { good: check.goodRows, n: check.badRows })}
              </button>
            )}
            <button type="button" className="button" onClick={studio.csv.back}>
              {t("bad.change")}
            </button>
            <button type="button" className="button" onClick={() => void leave(studio)}>
              {t("csv.cancel")}
            </button>
          </div>
        </>
      }
      right={<BadRows draft={draft} rows={check.bad} all={check.badRows} />}
    />
  );
}

/** How many of the wrong rows are shown at once. */
const mostBad = 50;

function BadRows({ draft, rows, all }: { draft: CsvDraft; rows: BadRow[]; all: number }) {
  const texts = useTexts();
  const { t, count } = texts;
  const more = all - Math.min(rows.length, mostBad);
  return (
    <>
      <h2 className="text-[28px] leading-[30px]">{t("bad.where")}</h2>
      <ol className="mt-4.5 border-t-2 border-ink">
        {rows.slice(0, mostBad).map((row, index) => {
          const reason = translateReason(row.reason, texts);
          return (
            <li key={index} className="border-b border-rule pt-4 pb-4.5">
              <div className="mb-2.5 flex flex-wrap items-baseline gap-x-4.5">
                <h3 className="text-xl leading-6 font-bold">{t("bad.line", { line: count(row.line) })}</h3>
                <span className="text-sm font-semibold">
                  <Words message={reason} />
                </span>
                <span className="ml-auto text-sm text-second">
                  {row.column !== null && <span className="mono">{row.column}, </span>}
                  {t("bad.expected")} <span className="mono">{expectedText(row, texts)}</span>
                </span>
              </div>
              <Record row={row} draft={draft} />
            </li>
          );
        })}
      </ol>
      {more > 0 && <p className="mt-3 text-sm text-second">{t("bad.more", { n: more })}</p>}
    </>
  );
}

function expectedText(row: BadRow, { t }: Texts): string {
  const fields = /^(\d+) fields?$/.exec(row.expected)?.[1];
  return fields ? t("bad.fields", { n: Number(fields) }) : row.expected;
}

/** The record as it is in the file, with the field that is wrong. */
function Record({ row, draft }: { row: BadRow; draft: CsvDraft }) {
  const { t, list } = useTexts();
  const names = draft.columns.map((column) => column.name);
  const parts = fieldsOf(row.record, draft.delimiter);
  const at = row.column === null ? -1 : names.indexOf(row.column);
  const missing = row.column === null && parts.length < names.length ? names.slice(parts.length) : [];
  const field = parts[at];
  return (
    <div className="mono overflow-x-auto bg-pane px-3.5 py-3 text-[13.5px] leading-6 whitespace-pre" tabIndex={0} role="region" aria-label={t("bad.record", { line: row.line })}>
      {field ? (
        <>
          {row.record.slice(0, field[0])}
          <mark className="border-b-3 border-ink bg-vermilion px-1 py-0.5 font-semibold text-ink">
            {row.record.slice(field[0], field[1]) || " "}
          </mark>
          {row.record.slice(field[1])}
        </>
      ) : (
        row.record
      )}
      {missing.length > 0 && (
        <span className="ml-2 border-2 border-dashed border-ink px-2 font-semibold">
          {t("bad.missing", { n: missing.length, names: list(missing) })}
        </span>
      )}
    </div>
  );
}

/** Where the fields of a record begin and end. */
export function fieldsOf(record: string, delimiter: string): [number, number][] {
  const fields: [number, number][] = [];
  let begin = 0;
  let quoted = false;
  for (let index = 0; index < record.length; index += 1) {
    const sign = record[index];
    if (sign === '"') quoted = !quoted;
    else if (sign === delimiter && !quoted) {
      fields.push([begin, index]);
      begin = index + 1;
    }
  }
  fields.push([begin, record.length]);
  return fields;
}

/** The table is there. How much room each column needs, and why. */
function Loaded({ flow }: { flow: Extract<CsvFlow, { is: "loaded" }> }) {
  const studio = useStudio();
  const texts = useTexts();
  const { t, bytes, count, list } = texts;
  const { table, check, storage, draft, showBad } = flow;
  const stored = storage?.ok ? storage.value.reduce((all, column) => all + column.storedBytes, 0) : undefined;
  const lines = check.bad.slice(0, 6).map((row) => count(row.line));
  const more = check.badRows - lines.length;
  return (
    <Page
      left={
        <>
          <h1 className={head}>
            {stored === undefined
              ? t("loaded.titleShort", { table: table.name })
              : t("loaded.title", { text: bytes(draft.bytes), stored: bytes(stored) })}
          </h1>
          <p className="mt-2 mb-4.5 text-pretty">{t("loaded.text", { table: table.name })}</p>
          <div className="border-t-2 border-ink">
            <Facts
              facts={[
                [t("loaded.rows"), count(table.rows)],
                [t("loaded.left"), count(check.badRows)],
                [t("loaded.columns"), count(table.columns.length)],
              ]}
            />
          </div>
          {check.badRows > 0 && (
            <p className="mt-3.5 text-sm">
              {more > 0
                ? t("loaded.linesMore", { lines: lines.join(", "), more })
                : t("loaded.lines", { n: check.badRows, lines: list(lines) })}{" "}
              <button type="button" className="min-h-6 underline" aria-expanded={showBad} onClick={studio.csv.toggleBad}>
                {t(showBad ? "loaded.hide" : "loaded.why")}
              </button>
            </p>
          )}
          <button type="button" className="button button-main mt-5.5" onClick={() => void leave(studio)}>
            {t("loaded.back")}
          </button>
        </>
      }
      right={
        showBad ? (
          <BadRows draft={draft} rows={check.bad} all={check.badRows} />
        ) : storage?.ok ? (
          <Storage columns={storage.value} />
        ) : storage ? (
          <NotMeasured error={storage.error} />
        ) : (
          <p role="status">{t("loaded.measuring")}</p>
        )
      }
    />
  );
}

/** Cancelling a query also ends this, and it can be asked again. */
function NotMeasured({ error }: { error: EngineError }) {
  const studio = useStudio();
  const texts = useTexts();
  const { t } = texts;
  return (
    <div role="alert">
      <p>
        {t("loaded.notMeasured")}{" "}
        {error.code !== "cancelled" && <Words message={translateMessage(error.message, texts)} />}
      </p>
      <button type="button" className="button mt-3" onClick={() => void studio.csv.measure()}>
        {t("loaded.measure")}
      </button>
    </div>
  );
}

function Storage({ columns }: { columns: ColumnStorage[] }) {
  const texts = useTexts();
  const { t, bytes } = texts;
  const sum = (read: (column: ColumnStorage) => number) => columns.reduce((all, column) => all + read(column), 0);
  const most = Math.max(1, ...columns.map((column) => Math.max(column.plainBytes, column.storedBytes)));
  const cell = "border-t border-rule py-3";
  const width = (value: number) => `${Math.max(0.6, (value / most) * 100)}%`;
  const bars = (column: ColumnStorage) => (
    <>
      <div className="h-2.5 border border-ink" style={{ width: width(column.plainBytes) }} />
      <div className="mt-0.5 h-3.5 bg-ink" style={{ width: width(column.storedBytes) }} />
    </>
  );
  return (
    <>
      <h2 className="text-[28px] leading-[30px]">{t("storage.title")}</h2>
      <p className="mt-2 text-pretty">{t("storage.text")}</p>
      <div className="mt-4.5 overflow-x-auto border-t-2 border-ink" tabIndex={0} role="region" aria-label={t("storage.title")}>
        <table className="w-full table-fixed">
          <thead>
            <tr className="text-[13px] text-second">
              <th scope="col" className="w-[20%] py-2.5 max-[560px]:w-[27%]">
                {t("storage.column")}
              </th>
              <th scope="col" className="w-[32%] max-[560px]:w-auto">
                {t("storage.encoding")}
              </th>
              <th scope="col" className="max-[560px]:hidden">
                {t("storage.size")}
              </th>
              <th scope="col" className="w-[90px] text-right max-[560px]:w-[70px]">
                {t("storage.plain")}
              </th>
              <th scope="col" className="w-[90px] text-right max-[560px]:w-[60px]">
                {t("storage.stored")}
              </th>
            </tr>
          </thead>
          <tbody>
            {columns.map((column) => {
              const reason = translateChoice(column.reason, texts);
              return (
                <tr key={column.column}>
                  <th scope="row" className={`${cell} mono truncate pr-3 text-sm font-semibold`} title={column.column}>
                    {column.column}
                  </th>
                  <td className={`${cell} pr-4 text-sm leading-5`}>
                    <b className="font-semibold">
                      {capital(encodingName(column.encoding, texts), texts)}
                    </b>
                    <br />
                    <span className="text-second">
                      <Words message={reason} />
                    </span>
                    <div aria-hidden="true" className="mt-1.5 min-[561px]:hidden">
                      {bars(column)}
                    </div>
                  </td>
                  <td className={`${cell} max-[560px]:hidden`} aria-hidden="true">
                    {bars(column)}
                  </td>
                  <td className={`${cell} mono text-right text-sm`}>{bytes(column.plainBytes)}</td>
                  <td className={`${cell} mono text-right text-sm font-semibold`}>{bytes(column.storedBytes)}</td>
                </tr>
              );
            })}
          </tbody>
          <tfoot>
            <tr>
              <th scope="row" className="border-t-2 border-ink py-3 text-sm font-bold" colSpan={2}>
                {t("storage.all", { n: columns.length })}
              </th>
              <td className="border-t-2 border-ink max-[560px]:hidden" />
              <td className="mono border-t-2 border-ink text-right text-sm">{bytes(sum((column) => column.plainBytes))}</td>
              <td className="mono border-t-2 border-ink text-right text-sm font-semibold">
                {bytes(sum((column) => column.storedBytes))}
              </td>
            </tr>
          </tfoot>
        </table>
      </div>
    </>
  );
}
