import type { ReactNode } from "react";

/** A heading with a line above it and something small on the right. */
export function Section({ title, aside, children }: { title: string; aside?: ReactNode; children?: ReactNode }) {
  return (
    <section aria-label={title} className="border-t-2 border-ink pt-2">
      <div className="flex items-baseline justify-between gap-3 pb-1">
        <h2 className="text-[22px] leading-[25px]">{title}</h2>
        {aside !== undefined && <span className="text-sm text-second">{aside}</span>}
      </div>
      {children}
    </section>
  );
}

/** Names on the left and values on the right. */
export function Facts({ facts }: { facts: [name: string, value: string, strong?: boolean][] }) {
  return (
    <dl className="facts">
      {facts.map(([name, value, strong]) => (
        <div key={name}>
          <dt>{name}</dt>
          <dd className={strong ? "font-semibold" : undefined}>{value}</dd>
        </div>
      ))}
    </dl>
  );
}
