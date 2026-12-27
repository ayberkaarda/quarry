import { Component, type ReactNode } from "react";
import { useTexts } from "../i18n/context.tsx";
import { useStudio, useStudioState } from "../state/context.tsx";

interface Props {
  /** A view with something else in it is tried again. */
  about: readonly unknown[];
  children: ReactNode;
}
interface State {
  error: Error | null;
  about: readonly unknown[];
}

const isSame = (one: readonly unknown[], other: readonly unknown[]) => one.every((part, index) => Object.is(part, other[index]));

/**
 * Keeps a mistake in one view away from all others. The engine and its tables are outside of React, so nothing of them
 * is lost, and neither are the query and the way to the other views.
 */
export class Guard extends Component<Props, State> {
  override state: State = { error: null, about: this.props.about };

  static getDerivedStateFromError(error: unknown): Partial<State> {
    return { error: error instanceof Error ? error : new Error(String(error)) };
  }
  static getDerivedStateFromProps({ about }: Props, before: State): State | null {
    return isSame(about, before.about) ? null : { error: null, about };
  }

  override render(): ReactNode {
    const { error } = this.state;
    if (!error) return this.props.children;
    return (
      <Broken
        message={error.message}
        onAgain={() => {
          this.setState({ error: null });
        }}
      />
    );
  }
}

function Broken({ message, onAgain }: { message: string; onAgain: () => void }) {
  const { file } = useStudioState();
  const studio = useStudio();
  const { t } = useTexts();
  return (
    <main role="alert" className="px-6 pt-6 pb-8 max-wide:px-4">
      <h1>{t("broken.title")}</h1>
      <p className="mt-2.5 max-w-[640px] text-base leading-[23px]">{t("broken.text")}</p>
      <p lang="en" className="mono mt-4 max-w-[820px] bg-pane px-5 py-3 text-[13.5px] break-words">
        {message}
      </p>
      <div className="mt-6 flex flex-wrap gap-3">
        {file && (
          <button type="button" className="button button-next" onClick={studio.closeFile}>
            {t("file.close")}
          </button>
        )}
        <button type="button" className={`button ${file ? "" : "button-next"}`} onClick={onAgain}>
          {t("broken.again")}
        </button>
      </div>
    </main>
  );
}
