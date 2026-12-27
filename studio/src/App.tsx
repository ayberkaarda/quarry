import { useEffect, useMemo, useRef, useState } from "react";
import { TextsContext, useTexts } from "./i18n/context.tsx";
import { createTexts, type Language } from "./i18n/index.ts";
import { useRoute, type Route } from "./routes.ts";
import { StudioContext, useStudio, useStudioState } from "./state/context.tsx";
import type { Studio } from "./state/studio.ts";
import { Guard } from "./views/Broken.tsx";
import { CsvInput, CsvView } from "./views/Csv.tsx";
import { ErrorsView } from "./views/Errors.tsx";
import { MarksView } from "./views/Marks.tsx";
import { StagesView } from "./views/Stages.tsx";
import { StudioView } from "./views/Studio.tsx";
import { TimelineView } from "./views/Timeline.tsx";
import { WhyView } from "./views/Why.tsx";

const views = {
  studio: StudioView,
  why: WhyView,
  stages: StagesView,
  timeline: TimelineView,
  csv: CsvView,
  errors: ErrorsView,
  marks: MarksView,
} as const satisfies Record<Route, () => React.ReactNode>;

interface Props {
  studio: Studio;
  language: Language;
  /** Remembers the language for the next visit. */
  onLanguage: (language: Language) => void;
}

export function App({ studio, language: first, onLanguage }: Props) {
  const [language, setLanguage] = useState(first);
  const texts = useMemo(() => createTexts(language), [language]);
  return (
    <StudioContext value={studio}>
      <TextsContext value={texts}>
        <Page
          onLanguage={(next) => {
            setLanguage(next);
            onLanguage(next);
          }}
        />
      </TextsContext>
    </StudioContext>
  );
}

function Page({ onLanguage }: { onLanguage: (language: Language) => void }) {
  const route = useRoute();
  const { t, language } = useTexts();
  const { run, file } = useStudioState();
  const View = views[route];
  const place = useRef<HTMLDivElement>(null);
  const seen = useRef(route);
  const { over, ...drop } = useDrop();

  useEffect(() => {
    document.documentElement.lang = language;
    document.title = route === "studio" ? "Quarry Studio" : `${t(`nav.${route}`)} · Quarry Studio`;
  }, [language, route, t]);

  // A new view begins at its top, for the eyes and for the keyboard.
  useEffect(() => {
    if (seen.current === route) return;
    seen.current = route;
    scrollTo(0, 0);
    place.current?.focus({ preventScroll: true });
  }, [route]);

  // These two fill the window and scroll their halves.
  const fills = route === "studio" || route === "csv";
  return (
    <div className={`flex min-h-dvh flex-col ${fills ? "wide:h-dvh" : ""}`} {...drop}>
      <button
        type="button"
        className="button sr-only focus:not-sr-only focus:absolute focus:top-1 focus:left-2 focus:z-10"
        onClick={() => place.current?.focus()}
      >
        {t("nav.skip")}
      </button>
      <Head route={route} onLanguage={onLanguage} />
      <div ref={place} tabIndex={-1} className="flex min-h-0 flex-1 flex-col focus-visible:outline-none">
        <Guard about={[route, run, file]}>
          <View />
        </Guard>
      </div>
      {over && (
        <div className="pointer-events-none fixed inset-0 z-20 flex items-center justify-center border-8 border-ink bg-white/90">
          <p className="display text-[46px] leading-[48px] font-extrabold">{t("drop.here")}</p>
        </div>
      )}
    </div>
  );
}

const tabs = ["studio", "why", "stages", "timeline"] as const;

function Head({ route, onLanguage }: { route: Route; onLanguage: (language: Language) => void }) {
  const { t, language } = useTexts();
  const { tables, file, info } = useStudioState();
  const other: Language = language === "en" ? "tr" : "en";
  const own = tables?.filter((table) => table.origin !== "sample").length ?? 0;
  const current = route === "errors" || route === "marks" ? null : route;
  const link =
    "flex min-h-11 items-center px-3.5 text-[15px] whitespace-nowrap no-underline hover:bg-selected aria-[current=page]:bg-ink aria-[current=page]:font-semibold aria-[current=page]:text-white max-[560px]:px-2 max-[560px]:text-sm";
  return (
    <header className="flex min-h-[58px] flex-none flex-wrap items-center gap-x-7 border-b-2 border-ink px-6 max-wide:gap-x-3 max-wide:px-4 max-wide:pt-1.5 max-wide:pb-1.5">
      <a href="#/studio" className="display flex min-h-11 items-center text-[28px] leading-8 font-extrabold no-underline">
        QUARRY
      </a>
      <nav aria-label={t("nav.label")} className="flex gap-1 max-wide:order-last max-wide:-mx-2 max-wide:w-full max-wide:justify-between max-[560px]:gap-0">
        {tabs.map((tab) => (
          <a key={tab} href={`#/${tab}`} className={link} aria-current={current === tab ? "page" : undefined}>
            {t(`nav.${tab}`)}
          </a>
        ))}
      </nav>
      <div className="ml-auto flex items-center gap-x-4.5 text-sm text-second">
        <span className="max-[1180px]:hidden">
          {!tables ? t("head.noData") : own > 0 ? t("head.own", { n: own }) : t("head.sample")}
        </span>
        <span className="max-[1060px]:hidden">{file ? t("file.badge") : t(info ? "head.here" : "head.notReady")}</span>
        <button
          type="button"
          lang={other}
          className="min-h-11 px-1 text-ink underline"
          onClick={() => {
            onLanguage(other);
          }}
        >
          {other === "tr" ? "Türkçe" : "English"}
        </button>
        {route === "csv" ? (
          <span aria-current="page" className="text-[15px] font-bold text-ink">
            {t("nav.csv")}
          </span>
        ) : (
          <CsvInput className="button button-small">{t("nav.csv")}</CsvInput>
        )}
      </div>
    </header>
  );
}

/** Files can be dropped anywhere: a plan is opened, and everything else is read as CSV. */
function useDrop() {
  const studio = useStudio();
  const [over, setOver] = useState(false);
  const hasFile = (event: React.DragEvent) => event.dataTransfer.types.includes("Files");
  return {
    over,
    onDragOver: (event: React.DragEvent) => {
      if (!hasFile(event)) return;
      event.preventDefault();
      setOver(true);
    },
    onDragLeave: (event: React.DragEvent) => {
      if (!event.relatedTarget) setOver(false);
    },
    onDrop: (event: React.DragEvent) => {
      if (!hasFile(event)) return;
      event.preventDefault();
      setOver(false);
      const [file] = event.dataTransfer.files;
      if (!file) return;
      if (/\.(json|trace)$/i.test(file.name)) {
        location.hash = "#/timeline";
        void studio.openFile(file);
      } else if (studio.getState().tables) {
        location.hash = "#/csv";
        void studio.csv.open(file);
      }
    },
  };
}
