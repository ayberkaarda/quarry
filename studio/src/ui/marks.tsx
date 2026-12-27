/** The small signs that say the same as a colour. A text always stands next to them. */

export function Triangle({ filled, down = false }: { filled: boolean; down?: boolean }) {
  return (
    <svg width="12" height="12" viewBox="0 0 12 12" aria-hidden="true" className="flex-none">
      <path
        d={down ? "M6 11 L11.4 1 L0.6 1 Z" : "M6 1 L11.4 11 L0.6 11 Z"}
        fill={filled ? "currentColor" : "none"}
        stroke="currentColor"
        strokeWidth="1.4"
      />
    </svg>
  );
}

export type Progress = "waiting" | "running" | "done" | "stopped";

export function ProgressMark({ is }: { is: Progress }) {
  return (
    <svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true" className="flex-none">
      <rect x="1" y="1" width="12" height="12" fill={is === "done" ? "#111" : "#fff"} stroke="#111" strokeWidth="2" />
      {is === "running" && <rect x="1" y="7" width="12" height="6" fill="#111" />}
      {is === "stopped" && <path d="M3 3L11 11M11 3L3 11" stroke="#111" strokeWidth="1.8" />}
    </svg>
  );
}

export function Chevron({ open }: { open: boolean }) {
  return (
    <svg width="10" height="10" viewBox="0 0 10 10" aria-hidden="true" className="flex-none">
      <path d={open ? "M1 3l4 4 4-4" : "M3 1l4 4-4 4"} fill="none" stroke="currentColor" strokeWidth="2" />
    </svg>
  );
}

export function ArrowDown() {
  return (
    <svg width="14" height="16" viewBox="0 0 14 16" aria-hidden="true" className="flex-none">
      <path d="M7 1V14M2 9l5 5 5-5" fill="none" stroke="currentColor" strokeWidth="2" />
    </svg>
  );
}

/** The estimate as a black core inside of the rows that came. */
export function CoreSample() {
  return (
    <svg width="22" height="12" aria-hidden="true" className="flex-none">
      <rect width="22" height="12" fill="#ff4a1c" />
      <rect x="10" width="2" height="12" fill="#111" />
    </svg>
  );
}

export function DashSample() {
  return (
    <svg width="22" height="12" aria-hidden="true" className="flex-none">
      <path d="M0 6H22" stroke="#77776f" strokeWidth="2" strokeDasharray="6 4" />
    </svg>
  );
}

export function Swatch({ colour }: { colour: string }) {
  return <span aria-hidden="true" className="h-3 w-[22px] flex-none" style={{ background: colour }} />;
}
