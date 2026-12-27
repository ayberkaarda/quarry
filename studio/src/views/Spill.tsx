import { useTexts } from "../i18n/context.tsx";
import type { Block, Model } from "../plan/model.ts";
import { subtitle, title } from "../plan/words.ts";
import { ArrowDown } from "../ui/marks.tsx";
import { MemoryBar } from "./Failure.tsx";

const bytesOf = (block: Block) => block.core.actual?.memory?.spilledBytes ?? 0;
/** What all steps together have written to disk. */
export const writtenBytes = (model: Model) => model.blocks.reduce((all, block) => all + bytesOf(block), 0);

/** The step that wrote the most to disk, if there is one. */
export function spilledBlock(model: Model): Block | null {
  const most = model.blocks.reduce((best, block) => (bytesOf(block) > bytesOf(best) ? block : best), model.root);
  return bytesOf(most) > 0 ? most : null;
}

/** A step whose rows had no room: which of its parts went to disk. */
export function Spill({ model, block, onPlan }: { model: Model; block: Block; onPlan: () => void }) {
  const texts = useTexts();
  const { t, bytes } = texts;
  const memory = block.core.actual?.memory;
  if (!memory) return null;
  const { partitions, spilledPartitions, peakBytes } = memory;
  const stayed = partitions - spilledPartitions;
  const name = title(block, texts);
  const build = block.kind === "join" ? (block.steps.at(-1)?.actual?.inputRows[1] ?? null) : null;
  const buildBlock = [block.spine, ...block.sides].find((input) => input?.came === build) ?? null;
  const limit = model.document.measured?.memoryLimit ?? null;
  // More than this is one bar for several parts, or nobody could see them.
  const shown = Math.min(partitions, 32);
  const inMemory = Math.round((stayed / partitions) * shown);
  return (
    <div className="px-8 pt-6 pb-8 max-wide:px-4">
      <h1>{t("spill.title", { n: spilledPartitions, all: partitions })}</h1>
      <p className="mt-2.5 max-w-[820px] text-base leading-[23px] text-pretty">
        {buildBlock?.came != null && buildBlock.mark !== "fine"
          ? t("spill.expected", { name, rows: buildBlock.came, expected: buildBlock.expected })
          : t("spill.text", { name, detail: subtitle(block, texts) })}{" "}
        {t(stayed > 0 ? "spill.some" : "spill.all", { stayed, n: spilledPartitions })}
      </p>
      <section className="mt-6 max-w-[932px] border-t-2 border-ink pt-3">
        <div className="flex flex-wrap items-center gap-x-6 gap-y-1">
          <h2>{t("spill.parts", { name, n: partitions })}</h2>
          <span className="flex items-center gap-2 text-sm">
            <span aria-hidden="true" className="h-3.5 w-[18px] bg-ink" />
            {t("spill.stayed")}
          </span>
          <span className="flex items-center gap-2 text-sm">
            <span aria-hidden="true" className="flex h-4 w-[18px] items-center justify-center overflow-hidden border-2 border-ink">
              <span className="scale-75">
                <ArrowDown />
              </span>
            </span>
            {t("spill.went")}
          </span>
        </div>
        <div
          role="img"
          aria-label={t("spill.title", { n: spilledPartitions, all: partitions })}
          className="mt-5 grid gap-2.5 max-wide:gap-1"
          style={{ gridTemplateColumns: `repeat(${shown <= 16 ? shown : 16}, minmax(0, 1fr))` }}
        >
          {Array.from({ length: shown }, (_, index) => (
            <div
              key={index}
              className={`flex items-center justify-center border-2 border-ink ${index < inMemory ? "bg-ink" : ""} ${shown <= 16 ? "h-[150px]" : "h-[72px]"}`}
            >
              {index >= inMemory && <ArrowDown />}
            </div>
          ))}
        </div>
        <p className="mt-2 text-[13px] text-second">{t("spill.note")}</p>
      </section>
      {limit !== null && (
        <section className="mt-6 max-w-[932px] border-t-2 border-ink pt-3">
          <h2>{t("spill.memory")}</h2>
          <MemoryBar limit={limit} parts={[{ name, bytes: peakBytes, colour: "#111" }]} />
          <p className="mt-3">{t("spill.written", { bytes: bytes(writtenBytes(model)) })}</p>
        </section>
      )}
      <button type="button" className="button mt-7" onClick={onPlan}>
        {t("spill.back")}
      </button>
    </div>
  );
}
