import { useEffect, useState } from "react";
import { initialLanguage, translate, type Key, type Language } from "./i18n/index.ts";

type State = { is: "loading" } | { is: "ready"; version: string } | { is: "failed" };

export function App({ open }: { open: () => Promise<string> }) {
  const [language, setLanguage] = useState(() =>
    initialLanguage(localStorage.getItem("quarry.language"), navigator.language),
  );
  const [state, setState] = useState<State>({ is: "loading" });
  const t = (key: Key, values?: Record<string, string>) => translate(language, key, values);

  useEffect(() => {
    document.documentElement.lang = language;
  }, [language]);
  useEffect(() => {
    let current = true;
    open().then(
      (version) => {
        if (current) setState({ is: "ready", version });
      },
      () => {
        if (current) setState({ is: "failed" });
      },
    );
    return () => {
      current = false;
    };
  }, [open]);

  return (
    <main className="mx-auto max-w-3xl p-6">
      <header className="flex items-baseline justify-between">
        <h1 className="text-3xl font-bold">Quarry Studio</h1>
        <label className="flex gap-2">
          {t("language")}
          <select
            value={language}
            onChange={(event) => {
              const chosen = event.target.value as Language;
              localStorage.setItem("quarry.language", chosen);
              setLanguage(chosen);
            }}
          >
            <option value="en">English</option>
            <option value="tr">Türkçe</option>
          </select>
        </label>
      </header>
      <p role="status" className="mt-6">
        {state.is === "ready" ? t("engine.ready", { version: state.version }) : t(`engine.${state.is}`)}
      </p>
    </main>
  );
}
