/**
 * components/Static.tsx
 *
 * 06 Broker, 07 Evidence and the footer: text and links, every figure from the README (data/*.json).
 */

import { BLOB, LUMINA_URL, REPO_URL, SectionHead, TREE, WRITE_UP_URL } from "./Site";
import broker from "@/data/broker.json";
import repo from "@/data/repo.json";

const ext = { target: "_blank", rel: "noopener noreferrer" } as const;

export function BrokerSection() {
  const steps: [string, string, boolean][] = [
    ["Checked the account", `Flat in ${broker.symbol} with nothing open, or it refuses to start.`, false],
    ["Read the quote", `${broker.bid} bid, ${broker.ask} ask.`, false],
    ["Sent a buy limit", `1 share at ${broker.limit}, 5% below the bid, through the same risk engine and position keeper as the venue.`, true],
    ["Replaced it", `At ${broker.replacedAt}: cancel first, wait for Alpaca to confirm, then send the new order.`, true],
    ["Cancelled it", "Alpaca reported both orders cancelled with nothing filled.", false],
    ["Checked the end state", "The fills feed was empty at every poll; the account ended flat with nothing open.", false],
    ["Replayed the journal", `${broker.journalEntries} entries. An adapter rebuilt from that file alone, with Alpaca's recorded answers, reaches the same state.`, true],
  ];
  return (
    <section id="broker" className="scroll-mt-24" aria-labelledby="broker-h">
      <div id="broker-h">
        <SectionHead n="06" title="Broker">
          The same risk engine and position keeper in front of Alpaca&apos;s paper-trading API. The adapter writes every
          decision and every answer to a journal before acting on it, and fails closed: anything it can&apos;t account
          for halts it. A run in {broker.symbol} on {broker.date}, before the open:
        </SectionHead>
      </div>
      <ol className="panel rows mt-6">
        {steps.map(([title, text, hi], k) => (
          <li key={title} className="grid grid-cols-[28px_1fr] items-start gap-3 px-4 py-3 sm:grid-cols-[28px_13em_1fr]">
            <span
              className="mt-1.5 h-2.5 w-2.5 justify-self-center rounded-full border"
              style={hi ? { background: "var(--color-accent)", borderColor: "var(--color-accent)" } : { borderColor: "var(--color-ink)" }}
              aria-hidden="true"
            />
            <b className="font-medium">
              <span className="sr-only">Step {k + 1}: </span>
              {title}
            </b>
            <span className="col-start-2 text-sm text-muted sm:col-start-3">{text}</span>
          </li>
        ))}
      </ol>
      <p className="mt-3 text-xs text-muted">
        The site makes no broker calls; this is the README&apos;s record of the run. The endpoint is fixed to Alpaca&apos;s
        paper API and keys are read only from the environment. Code:{" "}
        <a className="underline" href={`${TREE}/src/broker`} {...ext}>
          src/broker
        </a>
        .
      </p>
    </section>
  );
}

export function EvidenceSection() {
  const items: [string, string, string, string][] = [
    [String(repo.tests), `GoogleTest cases, including fault injection, a P&L property test and a ${repo.stressEvents.toLocaleString("en-US")}-event stress test`, "tests/", `${TREE}/tests`],
    [String(repo.ciBuilds.length), `CI builds on every change: ${repo.ciBuilds.join(", ")}`, ".github/workflows", `${TREE}/.github/workflows`],
    ["=", "Replay and benchmark hashes match across MSVC and GCC", "bench/results", `${TREE}/bench/results`],
    [repo.version, `Order book, matching, risk, replay, benchmarks and the broker adapter: all ${repo.phases} phases`, "release", `${REPO_URL}/releases/tag/${repo.version}`],
  ];
  return (
    <section id="evidence" className="scroll-mt-24" aria-labelledby="evidence-h">
      <div id="evidence-h">
        <SectionHead n="07" title="Evidence">
          Each claim on this page points at the file that backs it. The figures here are checked against the README by a
          script on every build, so the page can&apos;t drift from the repository.
        </SectionHead>
      </div>
      <div className="mt-6 grid gap-3 sm:grid-cols-2 xl:grid-cols-4">
        {items.map(([big, text, label, href]) => (
          <a key={label} href={href} {...ext} className="panel block p-5 no-underline transition-colors hover:border-ink">
            <b className="block text-[34px] font-medium leading-none tracking-[-0.03em]">{big}</b>
            <span className="mt-3 block text-sm leading-snug text-muted">{text}</span>
            <span className="mt-4 block font-data text-xs text-muted">{label} ↗</span>
          </a>
        ))}
      </div>
      <p className="mt-4 text-sm text-muted">
        The engine in this page is built from the same sources by{" "}
        <a className="underline" href={`${TREE}/site/wasm`} {...ext}>
          site/wasm
        </a>
        , whose check replays the test fixtures to the pinned hashes ({repo.windowedHash}, {repo.completeHash}) before the
        site is published. Prices are integer ticks end to end; priority comes from arrival sequence numbers, never a
        clock. More in the{" "}
        <a className="underline" href={`${BLOB}/README.md`} {...ext}>
          README
        </a>
        .
      </p>
    </section>
  );
}

export function Footer() {
  return (
    <footer className="mt-10">
      <a href={LUMINA_URL} className="next text-ink">
        <small>Another project</small>
        <b>Lumina</b>
        <i aria-hidden="true">→</i>
      </a>
      <div className="mx-auto flex max-w-[1440px] flex-wrap justify-between gap-4 border-t border-border px-[var(--pad)] py-6 font-data text-xs text-muted">
        <a href={WRITE_UP_URL} className="hl min-h-0">
          ← Back to the write-up
        </a>
        <span>
          Fulcrum {repo.version} · MIT licence · market data from{" "}
          <a className="underline" href="https://lobsterdata.com" {...ext}>
            LOBSTER
          </a>
          , not included
        </span>
        <a href={REPO_URL} {...ext} className="hl min-h-0">
          GitHub ↗
        </a>
      </div>
    </footer>
  );
}
