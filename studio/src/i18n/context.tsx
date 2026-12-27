import { createContext, Fragment, use, type ReactNode } from "react";
import { createTexts, type Key, type Texts } from "./index.ts";

export const TextsContext = createContext<Texts>(createTexts("en"));

export const useTexts = () => use(TextsContext);

/** A text with elements in the places of its values, such as a name in the font for code. */
export function Rich({ k, values }: { k: Key; values: Record<string, ReactNode> }) {
  const { t } = useTexts();
  return t(k)
    .split(/(\{\w+\})/)
    .map((part, index) => {
      const name = /^\{(\w+)\}$/.exec(part)?.[1];
      return <Fragment key={index}>{name !== undefined && name in values ? values[name] : part}</Fragment>;
    });
}
