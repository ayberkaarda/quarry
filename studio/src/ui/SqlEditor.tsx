import { autocompletion, closeBrackets, closeCompletion, completionKeymap } from "@codemirror/autocomplete";
import { defaultKeymap, history, historyKeymap } from "@codemirror/commands";
import { PostgreSQL, sql } from "@codemirror/lang-sql";
import { HighlightStyle, indentUnit, syntaxHighlighting } from "@codemirror/language";
import { Compartment, EditorState, StateEffect, StateField } from "@codemirror/state";
import { Decoration, EditorView, keymap, lineNumbers, type DecorationSet } from "@codemirror/view";
import { tags } from "@lezer/highlight";
import { useEffect, useRef } from "react";
import type { TableInfo } from "../engine/api.ts";

export interface Marked {
  begin: number;
  end: number;
  /** The whole line or only the part. */
  whole: boolean;
}

interface Props {
  text: string;
  label: string;
  tables: readonly TableInfo[];
  marked: Marked | null;
  onChange: (text: string) => void;
  onRun: () => void;
}

const look = EditorView.theme({
  "&": { fontSize: "13.5px", backgroundColor: "transparent", color: "#111" },
  "&.cm-focused": { outline: "none" },
  ".cm-scroller": { fontFamily: "var(--font-mono)", lineHeight: "22px", overflow: "auto" },
  ".cm-content": { padding: "0", caretColor: "#111" },
  ".cm-line": { padding: "0 4px 0 0" },
  ".cm-gutters": { backgroundColor: "#f2f2ef", color: "#4a4a46", border: "0" },
  ".cm-lineNumbers .cm-gutterElement": { minWidth: "20px", padding: "0 12px 0 0" },
  ".cm-cursor": { borderLeftColor: "#111", borderLeftWidth: "2px" },
  "&.cm-focused > .cm-scroller > .cm-selectionLayer .cm-selectionBackground, .cm-selectionBackground": {
    backgroundColor: "#cfcfc9",
  },
  ".cm-tooltip": { border: "1px solid #111", borderRadius: "0", backgroundColor: "#fff" },
  ".cm-tooltip.cm-tooltip-autocomplete > ul": { fontFamily: "var(--font-mono)", fontSize: "13px", maxHeight: "220px" },
  ".cm-tooltip.cm-tooltip-autocomplete > ul > li": { padding: "4px 10px", lineHeight: "20px" },
  ".cm-tooltip-autocomplete ul li[aria-selected]": { backgroundColor: "#111", color: "#fff" },
  ".cm-completionIcon": { display: "none" },
  ".cm-completionDetail": { fontStyle: "normal", marginLeft: "12px", opacity: "1" },
  ".marked-line": { backgroundColor: "#ffd9cc" },
  ".marked-part": { backgroundColor: "#ffd9cc", fontWeight: "600" },
});

const colours = HighlightStyle.define([
  { tag: [tags.keyword, tags.typeName, tags.standard(tags.name)], fontWeight: "600" },
  { tag: [tags.string, tags.number, tags.bool, tags.null], color: "#a5300c" },
  { tag: tags.comment, color: "#5a5a55", fontStyle: "italic" },
]);

const setMarked = StateEffect.define<Marked | null>();

const markedField = StateField.define<DecorationSet>({
  create: () => Decoration.none,
  update(marks, transaction) {
    let next = marks.map(transaction.changes);
    for (const effect of transaction.effects) {
      if (!effect.is(setMarked)) continue;
      const { value } = effect;
      const { doc } = transaction.state;
      if (!value || value.begin >= doc.length) next = Decoration.none;
      else if (value.whole) {
        next = Decoration.set(Decoration.line({ class: "marked-line" }).range(doc.lineAt(value.begin).from));
      } else {
        const end = Math.min(value.end, doc.length);
        next =
          end > value.begin
            ? Decoration.set(Decoration.mark({ class: "marked-part" }).range(value.begin, end))
            : Decoration.none;
      }
    }
    return next;
  },
  provide: (field) => EditorView.decorations.from(field),
});

const schemaOf = (tables: readonly TableInfo[]) =>
  sql({
    dialect: PostgreSQL,
    upperCaseKeywords: true,
    schema: Object.fromEntries(
      tables.map((table) => [
        table.name,
        table.columns.map((column) => ({ label: column.name, detail: column.type, type: "property" })),
      ]),
    ),
  });

/**
 * The editor lives in a shadow root. There its rules can be a style sheet object, so that the page does not have to
 * allow inline styles.
 */
export function SqlEditor({ text, label, tables, marked, onChange, onRun }: Props) {
  const host = useRef<HTMLDivElement>(null);
  const view = useRef<EditorView | null>(null);
  const calls = useRef({ onChange, onRun });
  const parts = useRef({ schema: new Compartment(), label: new Compartment() });
  useEffect(() => {
    calls.current = { onChange, onRun };
  });

  useEffect(() => {
    const element = host.current;
    if (!element) return;
    const root = element.shadowRoot ?? element.attachShadow({ mode: "open", delegatesFocus: true });
    const editor = new EditorView({
      root,
      parent: root,
      state: EditorState.create({
        doc: text,
        extensions: [
          keymap.of([
            {
              key: "Mod-Enter",
              run: (current) => {
                closeCompletion(current);
                calls.current.onRun();
                return true;
              },
            },
          ]),
          lineNumbers(),
          history(),
          closeBrackets(),
          autocompletion({ activateOnTyping: true, icons: false }),
          // Also the names that are still being looked for.
          EditorView.domEventHandlers({
            blur: (_event, current) => {
              closeCompletion(current);
            },
          }),
          indentUnit.of("  "),
          // Tab leaves the editor, so that nobody is caught in it.
          keymap.of([...completionKeymap, ...historyKeymap, ...defaultKeymap]),
          parts.current.schema.of(schemaOf([])),
          parts.current.label.of(EditorView.contentAttributes.of({})),
          syntaxHighlighting(colours),
          look,
          markedField,
          EditorView.updateListener.of((update) => {
            if (update.docChanged) calls.current.onChange(update.state.doc.toString());
          }),
        ],
      }),
    });
    view.current = editor;
    return () => {
      editor.destroy();
      view.current = null;
    };
    // The text of the first frame. Later ones come through the next effect.
  }, []);

  useEffect(() => {
    const editor = view.current;
    if (editor && editor.state.doc.toString() !== text) {
      editor.dispatch({ changes: { from: 0, to: editor.state.doc.length, insert: text }, scrollIntoView: true });
    }
  }, [text]);

  useEffect(() => {
    view.current?.dispatch({ effects: setMarked.of(marked) });
  }, [marked, text]);

  useEffect(() => {
    view.current?.dispatch({ effects: parts.current.schema.reconfigure(schemaOf(tables)) });
  }, [tables]);

  useEffect(() => {
    const attributes = EditorView.contentAttributes.of({ "aria-label": label, spellcheck: "false", tabindex: "0" });
    view.current?.dispatch({ effects: parts.current.label.reconfigure(attributes) });
  }, [label]);

  return <div ref={host} data-editor="" className="focus-within:outline-3 focus-within:outline-offset-2 focus-within:outline-focus" />;
}
