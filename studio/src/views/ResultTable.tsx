import { useLayoutEffect, useMemo, useState, useSyncExternalStore } from "react";
import type { ResultInfo } from "../engine/api.ts";
import { useTexts } from "../i18n/context.tsx";
import type { ResultRows } from "../state/rows.ts";
import { useSize } from "../ui/useSize.ts";
import { isName, isNumber, shapeOf, writeCell } from "../ui/values.ts";

const rowHeight = 28;
const headHeight = 28;
/** Browsers stop at about 17 million pixels. Above this the bar at the side moves faster than the rows. */
const mostHeight = 12_000_000;
const barRoom = 110;
const mostShown = 200;

/** The rows of a result. Only the ones that can be seen are in the page. The lines of a plan are `code`: their spaces matter. */
export function ResultTable({ result, rows, code = false }: { result: ResultInfo; rows: ResultRows; code?: boolean }) {
  const texts = useTexts();
  const { t } = texts;
  const [frame, size] = useSize<HTMLDivElement>();
  const [scroll, setScroll] = useState(0);
  useSyncExternalStore(rows.subscribe, () => rows.version);

  const { rowCount, columns } = result;
  const full = rowCount * rowHeight;
  const height = Math.min(full, mostHeight);
  const view = Math.max(rowHeight, (size?.height ?? 300) - headHeight);
  const squeeze = full > height ? (full - view) / (height - view) : 1;
  const top = scroll * squeeze;
  const begin = Math.max(0, Math.floor(top / rowHeight) - 6);
  // Whatever the page around it does, there are never more rows than a very tall screen can show.
  const end = Math.min(rowCount, begin + mostShown, Math.ceil((top + view) / rowHeight) + 6);
  useLayoutEffect(() => {
    rows.want(begin, end);
  }, [rows, begin, end]);

  const { widths, bar, largest } = useMemo(
    () => measure(result, rows, code, (cell, index) => {
      const column = columns[index];
      return column ? writeCell(cell, column, texts) : "";
    }),
    [result, rows, code, columns, texts],
  );
  const wanted = widths.reduce((all, width) => all + width, 0);
  const free = (size?.width ?? 0) - wanted;
  const hasBar = bar >= 0 && free >= barRoom;
  const rest = Math.max(0, free - (hasBar ? barRoom : 0));
  const template = widths
    .map((width, index) => {
      const extra = index === bar && hasBar ? barRoom : 0;
      return `${Math.floor(width + extra + (index < columns.length - 1 ? rest / Math.max(1, columns.length - 1) : 0))}px`;
    })
    .join(" ");
  const line = { gridTemplateColumns: template, minWidth: Math.max(wanted, size?.width ?? 0) };
  const right = (index: number) => {
    const column = columns[index];
    return column !== undefined && isNumber(shapeOf(column.type)) && !(index === bar && hasBar);
  };

  // A table is no taller than its rows, and never pushes the rest of the page away.
  return (
    <div
      ref={frame}
      role="table"
      aria-label={t("result.title")}
      aria-rowcount={rowCount + 1}
      tabIndex={0}
      className="relative overflow-auto max-wide:max-h-[420px] wide:min-h-0 wide:flex-1"
      onScroll={(event) => {
        setScroll(event.currentTarget.scrollTop);
      }}
    >
      <div
        role="row"
        aria-rowindex={1}
        className="sticky top-0 z-10 grid h-7 items-center border-b border-rule bg-pane text-[13px] text-second"
        style={line}
      >
        {columns.map((column, index) => (
          <span
            key={index}
            role="columnheader"
            title={`${column.name} ${column.type}`}
            className={`truncate pr-3 last:pr-0 ${right(index) ? "text-right" : ""}`}
          >
            {column.name}
          </span>
        ))}
      </div>
      <div style={{ height }} className="relative">
        {Array.from({ length: end - begin }, (_, offset) => {
          const index = begin + offset;
          const cells = rows.row(index);
          return (
            <div
              key={index}
              role="row"
              aria-rowindex={index + 2}
              className="absolute left-0 grid items-center border-b border-rule text-sm"
              style={{ ...line, height: rowHeight, top: index * rowHeight - top + scroll }}
            >
              {columns.map((column, at) => {
                const cell = cells?.[at];
                const text = cell === undefined ? "" : writeCell(cell, column, texts);
                const number = isNumber(shapeOf(column.type));
                const long = text !== cell && cell != null ? cell : text;
                return (
                  <span
                    key={at}
                    role="cell"
                    title={long.length > 12 ? long : undefined}
                    className={`truncate pr-3 last:pr-0 ${code ? "mono whitespace-pre!" : ""} ${number || shapeOf(column.type) === "date" ? "mono" : ""} ${right(at) ? "text-right" : ""} ${cell === null ? "text-second italic" : ""}`}
                  >
                    {at === bar && hasBar ? (
                      <span className="flex items-center gap-2.5">
                        <span className="flex-none text-right" style={{ width: (widths[at] ?? 0) - 12 }}>
                          {text}
                        </span>
                        <span
                          aria-hidden="true"
                          className="h-2.5 bg-ink"
                          style={{ width: Math.max(1, (Number(cell ?? 0) / largest) * (barRoom - 14)) }}
                        />
                      </span>
                    ) : (
                      text
                    )}
                  </span>
                );
              })}
            </div>
          );
        })}
      </div>
    </div>
  );
}

/** Widths from the first rows, so that no column moves while somebody scrolls. */
function measure(result: ResultInfo, rows: ResultRows, code: boolean, write: (cell: string | null, index: number) => string) {
  const sample = Array.from({ length: Math.min(result.rowCount, 100) }, (_, index) => rows.row(index)).filter(
    (row) => row !== undefined,
  );
  const widths = result.columns.map((column, index) => {
    const longest = Math.max(0, ...sample.map((row) => write(row[index] ?? null, index).length));
    const wide = isNumber(shapeOf(column.type)) || shapeOf(column.type) === "date";
    // A line of a plan is as wide as it is, because its end says as much as its beginning.
    if (code) return longest * 8.6 + 14;
    return Math.min(280, Math.max(column.name.length * 7 + 14, longest * (wide ? 8.3 : 7.4) + 14, 44));
  });
  // One column of a short list is easier to compare as a length.
  const bar =
    result.rowCount > 1 && result.rowCount <= 100
      ? result.columns.findIndex((column) => isNumber(shapeOf(column.type)) && !isName(column))
      : -1;
  const values = bar < 0 ? [] : sample.map((row) => Number(row[bar] ?? 0));
  const usable = values.length > 0 && values.every((value) => value >= 0) && Math.max(...values) > 0;
  return { widths, bar: usable ? bar : -1, largest: Math.max(1e-9, ...values) };
}
