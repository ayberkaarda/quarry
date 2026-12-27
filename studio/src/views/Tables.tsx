import type { TableInfo } from "../engine/api.ts";
import { useTexts } from "../i18n/context.tsx";

const room = 165;

/** Before the first run: what there is to ask about. The width of a band is the number of rows. */
export function Tables({ tables, done = false }: { tables: TableInfo[]; done?: boolean }) {
  const { t } = useTexts();
  const most = Math.max(1, ...tables.map((table) => table.rows));
  const sorted = [...tables].sort((a, b) => b.rows - a.rows);
  return (
    <div className="px-12 pt-6 pb-8 max-wide:px-4">
      <h1>{t(done ? "tables.titleDone" : "tables.title")}</h1>
      <p className="mt-2.5 max-w-[640px] text-base leading-[23px] text-pretty">
        {t(done ? "tables.textDone" : "tables.text")}
      </p>
      <div className="mt-7 max-w-[900px]">
        {sorted.map((table) => {
          const height = (table.rows / most) * 96;
          return (
            <section
              key={table.name}
              aria-label={t("tables.label", { name: table.name })}
              className="flex items-center gap-7 border-t-2 border-ink pt-3.5 pb-4 max-wide:flex-wrap max-wide:gap-x-5 max-wide:gap-y-3"
            >
              <div className="w-[150px] flex-none max-wide:w-[120px]">
                <h2 className="truncate text-[26px] leading-7" title={table.name}>
                  {table.name}
                </h2>
                <div className="mono text-sm">{t("rows", { n: table.rows })}</div>
              </div>
              <div aria-hidden="true" className="flex h-24 flex-none items-center max-wide:h-12" style={{ width: room + 5 }}>
                {height < 2 ? (
                  <div className="flex-1 border-t-2 border-dashed border-thin" />
                ) : (
                  <div className="max-h-full flex-1 bg-flow" style={{ height }} />
                )}
                <div className="max-h-full w-[5px] flex-none bg-ink" style={{ height: Math.max(30, height) }} />
              </div>
              <dl className="flex min-w-0 flex-1 flex-wrap gap-x-5.5 gap-y-1.5 max-wide:basis-full">
                {table.columns.map((column) => (
                  <div key={column.name} className="text-sm leading-[19px]">
                    <dt className="mono font-semibold">{column.name}</dt>
                    <dd className="text-[13px] text-second">{column.type}</dd>
                  </div>
                ))}
              </dl>
            </section>
          );
        })}
        <p className="border-t border-rule pt-2.5 text-[13px] text-second">{t("tables.dashed")}</p>
      </div>
    </div>
  );
}
