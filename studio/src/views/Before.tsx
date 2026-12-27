import { useTexts } from "../i18n/context.tsx";

/** A view that needs a run, before there was one. */
export function Before({ view }: { view: "why" | "stages" | "timeline" }) {
  const { t } = useTexts();
  return (
    <main className="px-6 pt-6 pb-8 max-wide:px-4">
      <h1>{t(`before.${view}`)}</h1>
      <p className="mt-2.5 max-w-[640px] text-base leading-[23px]">{t("before.text")}</p>
      <a href="#/studio" className="button button-next mt-6">
        {t("before.go")}
      </a>
    </main>
  );
}
