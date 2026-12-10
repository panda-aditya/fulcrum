/**
 * components/Site.tsx
 *
 * The pieces shared with adityapanda.dev: the mark, and the header whose mark and name lead home, with
 * "/ Fulcrum" saying where you are, the section pills, the write-up and the code.
 */

export const SITE_URL = "https://adityapanda.dev";
export const WRITE_UP_URL = "https://adityapanda.dev/projects/fulcrum";
export const REPO_URL = "https://github.com/panda-aditya/fulcrum";
export const BLOB = `${REPO_URL}/blob/main`;
export const TREE = `${REPO_URL}/tree/main`;
export const LUMINA_URL = "https://panda-aditya.github.io/lumina-engine/";

export const SECTIONS = [
  ["book", "Book"],
  ["matching", "Matching"],
  ["risk", "Risk"],
  ["replay", "Replay"],
  ["speed", "Speed"],
  ["broker", "Broker"],
] as const;

export function Mark() {
  return (
    <span className="mark" aria-hidden="true">
      {Array.from({ length: 9 }, (_, k) => (
        <i key={k} />
      ))}
    </span>
  );
}

export function SiteHeader() {
  return (
    <header className="sticky top-0 z-30 border-b border-border bg-canvas/85 backdrop-blur-md">
      <div className="mx-auto flex max-w-[1440px] flex-wrap items-center justify-between gap-x-6 gap-y-2 px-[var(--pad)] py-3">
        <div className="flex items-center gap-3">
          <a href={SITE_URL} className="flex min-h-11 items-center gap-3 no-underline" aria-label="Aditya Panda, home">
            <Mark />
            <b className="text-base font-semibold tracking-[-0.01em]">Aditya Panda</b>
          </a>
          <span className="font-data text-xs uppercase tracking-[0.08em] text-muted">/ Fulcrum</span>
        </div>
        <nav aria-label="Sections" className="order-3 flex w-full gap-1.5 overflow-x-auto lg:order-none lg:w-auto">
          {SECTIONS.map(([id, label]) => (
            <a key={id} href={`#${id}`} className="pill shrink-0">
              {label}
            </a>
          ))}
        </nav>
        <nav aria-label="Elsewhere" className="flex items-center gap-2">
          <a href={WRITE_UP_URL} className="hl px-2">
            <span aria-hidden="true">←&nbsp;</span>Write-up
          </a>
          <a
            href={REPO_URL}
            className="pill min-h-11 px-4 text-ink"
            target="_blank"
            rel="noopener noreferrer"
            aria-label="Fulcrum on GitHub (opens in a new tab)"
          >
            GitHub ↗
          </a>
        </nav>
      </div>
    </header>
  );
}

/** A numbered section heading: "01 The book" */
export function SectionHead({ n, title, children }: { n: string; title: string; children?: React.ReactNode }) {
  return (
    <>
      <h2 className="doc-h">
        <i>{n}</i>
        {title}
      </h2>
      {children && <p className="prose-mute mt-4 max-w-[66ch]">{children}</p>}
    </>
  );
}
