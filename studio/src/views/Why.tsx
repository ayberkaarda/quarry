import { useMemo, useState } from "react";
import { useTexts } from "../i18n/context.tsx";
import { translateMessage } from "../i18n/messages.ts";
import { joinsOf, layoutPair, measurePair, type PairMeasures } from "../plan/layout.ts";
import { createModel, offBy, wrongFrom, type Block, type Model } from "../plan/model.ts";
import { renameTables, tableNames } from "../plan/names.ts";
import { PlanCanvas } from "../plan/PlanCanvas.tsx";
import type { Joins, Order, PlanDocument } from "../plan/types.ts";
import { capital, title, word } from "../plan/words.ts";
import { useStudio, useStudioState } from "../state/context.tsx";
import type { Forced, Measurement } from "../state/studio.ts";
import { useSize } from "../ui/useSize.ts";
import { Before } from "./Before.tsx";

const planHeight = 620;
/** How many of the orders are shown at first. */
const first = 5;

/** The orders of the joins that lost, and what happens if one of them is used. */
export function WhyView() {
  const { run } = useStudioState();
  const { t } = useTexts();
  const finished = run.is === "finished" ? run.finished : null;
  if (!finished?.plan) return <Before view="why" />;
  const { plan, measurement, repeatable } = finished;
  const groups = plan.decisions.joins;
  const joins = [...groups].sort((a, b) => b.orders.length - a.orders.length)[0];
  if (!joins || joins.orders.length < 2) {
    const [head, body] = !joins
      ? (["why.noJoins", "why.noJoinsText"] as const)
      : joins.exhaustive
        ? (["why.fixed", "why.fixedText"] as const)
        : (["why.head.compared", "why.oneOrder"] as const);
    return (
      <main className="px-6 pt-6 pb-8 max-wide:px-4">
        <h1>{t(head)}</h1>
        <p className="mt-2.5 max-w-[640px] text-base leading-[23px] text-pretty">{t(body)}</p>
        {joins?.note && (
          <p lang="en" className="mt-2 text-sm text-second">
            {joins.note}
          </p>
        )}
        <a href="#/stages" className="button button-next mt-6">
          {t("nav.stages")}
        </a>
      </main>
    );
  }
  return (
    <Orders key={plan.query} joins={joins} plan={plan} chosen={measurement} others={groups.length - 1} repeatable={repeatable} />
  );
}

interface OrdersProps {
  joins: Joins;
  plan: PlanDocument;
  /** Null if the query was only explained. */
  chosen: Measurement | null;
  others: number;
  repeatable: boolean;
}

function Orders({ joins, plan, chosen, others, repeatable }: OrdersProps) {
  const { forced, comparing, engine } = useStudioState();
  const studio = useStudio();
  const texts = useTexts();
  const { t, time, milliseconds } = texts;
  const [all, showAll] = useState(false);
  const best = joins.orders.find((order) => order.chosen) ?? joins.orders[0];
  const other = joins.orders.find((order) => order.order === comparing) ?? null;
  const known = forced.find((one) => one.order === comparing) ?? null;
  const measured = known?.answer?.ok ? known.answer.value : null;
  const chosenModel = useMemo(() => createModel(plan), [plan]);
  const forcedModel = useMemo(() => (measured ? createModel(measured.plan) : null), [measured]);
  const measures = useMemo(
    () => measurePair(forcedModel ? [chosenModel, forcedModel] : [chosenModel], planHeight),
    [chosenModel, forcedModel],
  );
  const names = useMemo(() => tableNames(joins), [joins]);
  if (!best) return null;

  // The order of the query is in the list even if the search left it out early.
  const considered = Math.max(joins.considered, joins.orders.length);
  const cost = other ? other.milliseconds - best.milliseconds : 0;
  const clock = measured && chosen ? chosen.milliseconds - measured.milliseconds : 0;
  const same = Math.abs(clock) < (chosen?.milliseconds ?? 0) * 0.03;
  const head = measured
    ? t(same ? "why.head.same" : clock > 0 ? "why.head.slower" : "why.head.faster", {
        cost: time(cost),
        clock: time(Math.abs(clock)),
      })
    : t(joins.exhaustive ? "why.head.chosen" : "why.head.compared", { n: considered });
  const shown = joins.orders.filter((order, index) => all || index < first || order.written || order.order === comparing);
  const longest = Math.max(
    ...shown.map((order) => order.milliseconds),
    chosen?.milliseconds ?? 0,
    ...forced.map((one) => (one.answer?.ok ? one.answer.value.milliseconds : 0)),
  );

  return (
    <main className="px-6 pt-5.5 pb-6 max-wide:px-4">
      <h1>{head}</h1>
      <div className="mt-5 grid gap-x-12 gap-y-8 min-[1300px]:grid-cols-[auto_minmax(380px,1fr)]">
        <div className="grid gap-6 max-[1299px]:order-last min-[920px]:grid-cols-[424px_424px]">
          <PlanColumn
            name={t("why.chosen")}
            measurement={chosen}
            cost={best.milliseconds}
            model={chosenModel}
            measures={measures}
          />
          {measured && forcedModel && other ? (
            <PlanColumn
              name={t("why.forced")}
              measurement={measured}
              cost={other.milliseconds}
              model={forcedModel}
              measures={measures}
            />
          ) : (
            <section aria-label={t("why.forced")} className="border-t-2 border-ink pt-3">
              <div className="flex h-full min-h-[180px] items-center justify-center border-2 border-dashed border-thin p-8 text-center text-pretty">
                {known && !known.answer
                  ? t("why.measuring")
                  : known?.answer && !known.answer.ok
                    ? translateMessage(known.answer.error.message, texts).text
                    : t(chosen ? "why.empty" : "why.onlyExplained")}
              </div>
            </section>
          )}
        </div>
        <div className="min-w-0">
          <section aria-label={t("why.list")} className="border-t-2 border-ink pt-3">
            <h2>
              {joins.exhaustive
                ? capital(t(considered <= shown.length ? "why.all" : "why.of", { count: word(considered, texts), n: considered }), texts)
                : t("why.compared")}
            </h2>
            <p className="mt-1 text-sm leading-5 text-second text-pretty">
              {t(`why.algorithm.${joins.algorithm.replaceAll(" ", "") as "dynamicprogramming"}`)} {t("why.cost")}
              {others > 0 && ` ${t("why.others", { n: others })}`}
              {chosen && !repeatable && ` ${t("why.notAgain")}`}
            </p>
            <table className="mt-1.5 w-full table-fixed">
              <thead>
                <tr className="text-[13px] text-second">
                  <th scope="col" className="py-1.5">
                    {t("why.order")}
                  </th>
                  <th scope="col" className="w-[62px] text-right max-[560px]:w-[48px]">
                    {t("why.costHead")}
                  </th>
                  <th scope="col" className="w-[72px] text-right max-[560px]:w-[74px]">
                    {t("why.measured")}
                  </th>
                  <th scope="col" className="w-[92px] max-[560px]:w-[74px]">
                    <span className="sr-only">{t("why.action")}</span>
                  </th>
                </tr>
              </thead>
              <tbody>
                {shown.map((order) => (
                  <OrderRow
                    key={order.order}
                    order={order}
                    name={renameTables(order.order, names)}
                    forced={forced.find((one) => one.order === order.order) ?? null}
                    comparing={order.order === comparing}
                    own={order.chosen ? (chosen?.milliseconds ?? null) : null}
                    longest={longest}
                    canRun={engine.phase === "ready" && repeatable && chosen !== null}
                    onForce={() => void studio.force(order.order)}
                  />
                ))}
              </tbody>
            </table>
            {joins.orders.length > (all ? first : shown.length) && (
              <button
                type="button"
                className="mt-1 min-h-9 text-sm font-semibold underline"
                onClick={() => {
                  showAll(!all);
                }}
              >
                {t(all ? "why.fewer" : "why.more", { n: joins.orders.length })}
              </button>
            )}
          </section>
          <section aria-label={t("why.tipped")} aria-live="polite" className="mt-4 border-t-2 border-ink pt-3">
            <h2>{t("why.tipped")}</h2>
            <p className="mt-1.5 text-pretty">
              {measured && forcedModel
                ? tip(chosenModel, forcedModel, texts)
                : `${t("why.margin", { cost: milliseconds((joins.orders.find((order) => !order.chosen)?.milliseconds ?? 0) - best.milliseconds) })} ${reason(joins.orders.find((order) => !order.chosen), names, texts)}`}
            </p>
          </section>
        </div>
      </div>
    </main>
  );
}

interface RowProps {
  order: Order;
  name: string;
  forced: Forced | null;
  comparing: boolean;
  own: number | null;
  longest: number;
  canRun: boolean;
  onForce: () => void;
}

function OrderRow({ order, name, forced, comparing, own, longest, canRun, onForce }: RowProps) {
  const { t, milliseconds } = useTexts();
  const measured = own ?? (forced?.answer?.ok ? forced.answer.value.milliseconds : null);
  const strong = order.chosen || comparing;
  const wide = (value: number) => `${Math.max(1, (value / longest) * 100)}%`;
  const cell = "border-t border-rule pt-2.5 align-top";
  return (
    <tr>
      <th scope="row" className={`${cell} pr-2 pb-2.5 font-normal`}>
        <span className={`mono block text-[13.5px] leading-[18px] ${strong ? "font-semibold" : ""}`}>{name}</span>
        <span aria-hidden="true" className="mt-1 block h-1.5 border border-ink" style={{ width: wide(order.milliseconds) }} />
        <span
          aria-hidden="true"
          className={`mt-0.5 block h-2.5 ${order.chosen ? "bg-vermilion" : "bg-ink"}`}
          style={{ width: measured === null ? 0 : wide(measured) }}
        />
        {order.written && <span className="mt-1 block text-[13px] text-second">{t("why.written")}</span>}
      </th>
      <td className={`${cell} mono text-right text-sm`}>{milliseconds(order.milliseconds)}</td>
      <td className={`${cell} text-right text-sm ${measured === null ? "text-second" : "mono font-semibold"}`}>
        {measured === null ? t("why.notRun") : milliseconds(measured)}
      </td>
      <td className={`${cell} pl-2 text-right`}>
        {order.chosen ? (
          <span className="inline-block pt-2.5 text-sm font-semibold">{t("why.isChosen")}</span>
        ) : (
          <button
            type="button"
            className={`button button-small w-full max-[560px]:px-1 max-[560px]:text-[13px] ${comparing ? "button-next" : ""}`}
            aria-pressed={comparing}
            aria-disabled={!canRun && !forced?.answer}
            onClick={onForce}
          >
            {t(comparing ? (forced?.answer ? "why.isForced" : "why.runs") : forced?.answer ? "why.show" : "why.force")}
          </button>
        )}
      </td>
    </tr>
  );
}

function PlanColumn(props: {
  name: string;
  measurement: Measurement | null;
  cost: number;
  model: Model;
  measures: PairMeasures;
}) {
  const { name, measurement, cost, model, measures } = props;
  const { t, time } = useTexts();
  const [frame, size] = useSize<HTMLDivElement>();
  const width = Math.min(424, Math.max(300, size?.width ?? 424));
  const layout = useMemo(() => layoutPair(model, measures, planHeight, width), [model, measures, width]);
  return (
    <section aria-label={name} className="min-w-0 border-t-2 border-ink pt-3">
      <div className="text-sm leading-[18px] font-semibold">{name}</div>
      <div className="flex items-end justify-between gap-3">
        <div className="display text-[46px] leading-[46px] font-extrabold whitespace-nowrap">
          {time(measurement ? measurement.milliseconds : cost)}
        </div>
        <div className="text-right text-sm leading-[19px] text-second">
          {measurement ? (
            <>
              {t("why.median", { n: measurement.runs })}
              <br />
              {t("why.predicted")} <span className="mono">{time(cost)}</span>
            </>
          ) : (
            <>
              {t("why.predicted")}
              <br />
              {t("why.notRun")}
            </>
          )}
        </div>
      </div>
      <div ref={frame} className="mt-2 overflow-x-auto">
        <PlanCanvas model={model} layout={layout} detail="pair" label={name} />
      </div>
    </section>
  );
}

/** What the engine says about an order that lost, in the language of the page. */
function reason(order: Order | undefined, names: Map<string, string>, { t }: ReturnType<typeof useTexts>): string {
  const pattern =
    /^(?<step>.+) takes (?<cost>[\d.,]+) ms and gives (?<rows>[\d.,]+) rows\. The dearest step that only the chosen order has is (?<own>.+) with (?<ownCost>[\d.,]+) ms and (?<ownRows>[\d.,]+) rows\.$/;
  const found = pattern.exec(order?.reason ?? "")?.groups;
  if (!found) return "";
  const number = (text = "") => Number(text.replaceAll(",", ""));
  return t("why.reason", {
    step: renameTables(found["step"] ?? "", names),
    rows: number(found["rows"]),
    own: renameTables(found["own"] ?? "", names),
    ownRows: number(found["ownRows"]),
  });
}

/** What the first join of each plan leaves, or the first one after a common beginning. */
export function tip(chosen: Model, forced: Model, texts: ReturnType<typeof useTexts>): string {
  const { t, factor } = texts;
  const joins = (model: Model) => joinsOf(model).filter((block) => block.kind === "join");
  const [own, other] = [joins(chosen).reverse(), joins(forced).reverse()];
  const apart = own.findIndex((join, index) => {
    const twin = other[index];
    return !twin || twin.came !== join.came || title(twin, texts) !== title(join, texts);
  });
  const sentence = (join: Block | undefined) => {
    if (!join) return "";
    const values = { name: title(join, texts), expected: join.expected, came: join.came ?? 0, factor: factor(offBy(join)) };
    return t(offBy(join) < wrongFrom ? "why.tip.close" : "why.tip.far", values);
  };
  const [common, next, twin] = [own[apart - 1], own[apart], other[apart]];
  const begin =
    common && next && twin
      ? t("why.tip.both", {
          name: title(common, texts),
          own: title(next, texts),
          came: next.came ?? 0,
          other: title(twin, texts),
          otherCame: twin.came ?? 0,
        })
      : `${sentence(own[0])} ${sentence(other[0])}`;
  const most = (all: Block[]) => Math.max(...all.map((join) => join.came ?? 0));
  return `${begin} ${t("why.tip.most", { chosen: most(own), forced: most(other) })}`;
}
