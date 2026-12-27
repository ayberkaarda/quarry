import { tokens } from "./sql.ts";

export function SqlLine({ text }: { text: string }) {
  return tokens(text).map((token, index) => (
    <span
      key={index}
      className={token.is === "word" ? "font-semibold" : token.is === "value" ? "text-literal" : undefined}
    >
      {token.text}
    </span>
  ));
}

/** A query that cannot be edited, with the numbers of its lines. */
export function SqlText({ text, label }: { text: string; label: string }) {
  return (
    <div role="region" aria-label={label} tabIndex={0} className="mono max-h-[352px] overflow-auto text-[13.5px] leading-[22px]">
      {text.split("\n").map((line, index) => (
        <div key={index} className="flex w-max whitespace-pre">
          <span aria-hidden="true" className="mr-3 w-5 flex-none text-right text-second">
            {index + 1}
          </span>
          <SqlLine text={line} />
        </div>
      ))}
    </div>
  );
}
