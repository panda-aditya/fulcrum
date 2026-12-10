/**
 * components/ReplaySection.tsx
 *
 * 04 Replay: the repository's own LOBSTER-format fixture, replayed in the page by the real Replayer a few dozen
 * messages a frame, ending on the hash the native test suite pins. Then the measured results on LOBSTER's real
 * samples and on the generated streams, from the README.
 */

"use client";

import { useEffect, useRef, useState } from "react";
import { BLOB, SectionHead } from "./Site";
import { useMarket } from "./MarketProvider";
import { BASE, type ReplayProgress, type ReplayRun } from "@/lib/fulcrum";
import { n } from "@/lib/format";
import samples from "@/data/samples.json";
import generated from "@/data/generated.json";
import repo from "@/data/repo.json";

const FIXTURES = {
  windowed: {
    label: "5 levels, windowed",
    note: "A generated stream with every message a 5-level LOBSTER file leaves out left out, so the replay has to rebuild what it can't see.",
    messages: "synthetic_message_5_windowed.csv",
    book: "synthetic_orderbook_5_windowed.csv",
    config: {},
    hash: repo.windowedHash,
  },
  complete: {
    label: "5 levels, complete",
    note: "The same generator with every message kept, checked against an orderbook file from an independent Python book.",
    messages: "synthetic_message_5.csv",
    book: "synthetic_orderbook_5.csv",
    config: { complete: true },
    hash: repo.completeHash,
  },
} as const;
type FixtureKey = keyof typeof FIXTURES;

export default function ReplaySection() {
  const { F } = useMarket();
  const [which, setWhich] = useState<FixtureKey>("windowed");
  const [p, setP] = useState<ReplayProgress | null>(null);
  const [total, setTotal] = useState(0);
  const [running, setRunning] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const runRef = useRef<ReplayRun | null>(null);
  const raf = useRef(0);

  const alive = useRef(true);
  useEffect(() => {
    alive.current = true;
    return () => {
      alive.current = false;
      cancelAnimationFrame(raf.current);
      runRef.current?.delete();
      runRef.current = null;
    };
  }, []);

  async function start() {
    if (!F) return;
    cancelAnimationFrame(raf.current);
    runRef.current?.delete();
    runRef.current = null;
    setError(null);
    setP(null);
    setRunning(true);
    const f = FIXTURES[which];
    try {
      const [m, b] = await Promise.all(
        [f.messages, f.book].map((name) =>
          fetch(`${BASE}/fixtures/${name}`).then((r) => {
            if (!r.ok) throw new Error(`${name}: HTTP ${r.status}`);
            return r.text();
          }),
        ),
      );
      if (!alive.current) return; // the section went away while the files loaded
      setTotal(m.split("\n").filter((l) => l.trim()).length);
      const run = new F.ReplayRun();
      runRef.current = run;
      const first = run.init(m, b, f.config);
      if (!first.ok) throw new Error(first.message);
      setP(first);
      // about two seconds from start to finish, whatever the file's size
      const per = Math.max(1, Math.ceil(m.split("\n").length / 120));
      const tick = () => {
        const r = run.step(per);
        if (!r.ok) {
          setError(r.message);
          setRunning(false);
          return;
        }
        setP(r);
        if (r.done) setRunning(false);
        else raf.current = requestAnimationFrame(tick);
      };
      raf.current = requestAnimationFrame(tick);
    } catch (e) {
      setError(e instanceof Error ? e.message : String(e));
      setRunning(false);
    }
  }

  const s = p?.stats;
  const f = FIXTURES[which];
  const matches = p?.done && p.hashHex === f.hash;
  return (
    <section id="replay" className="scroll-mt-24" aria-labelledby="replay-h">
      <div id="replay-h">
        <SectionHead n="04" title="Replay">
          The replayer feeds a LOBSTER message file through the venue and checks the book against the file&apos;s own
          orderbook after every message. Executions aren&apos;t copied: each becomes an immediate-or-cancel order, so the
          matching engine decides which resting order fills. Run the repository&apos;s test fixture here, in the
          WebAssembly build: it has to end on the hash the native test suite pins.
        </SectionHead>
      </div>
      <div className="panel mt-6">
        <div className="panel-top">
          <div className="seg" role="group" aria-label="Fixture">
            {(Object.keys(FIXTURES) as FixtureKey[]).map((k) => (
              <button key={k} type="button" aria-pressed={which === k} disabled={running} onClick={() => (setWhich(k), setP(null))}>
                {FIXTURES[k].label}
              </button>
            ))}
          </div>
          <button type="button" className="pill text-ink" onClick={start} disabled={!F || running}>
            {running ? "Replaying…" : p?.done ? "Run it again" : "Run the replay"}
          </button>
        </div>
        <p className="px-4 pt-3 text-sm text-muted">{f.note}</p>
        <div className="grid grid-cols-2 border-b border-border sm:grid-cols-4">
          {[
            [s ? n(s.messages) : "0", "Messages"],
            [s ? `${n(s.rowsAgreed)} / ${n(s.rowsScored)}` : "0 / 0", "Rows agreeing"],
            [s ? `${n(s.executionsAgreed)}` : "0", "Fills agreeing"],
            [s ? n(s.executionsUnverifiable) : "0", "Unverifiable"],
          ].map(([v, l]) => (
            <div key={l} className="stat border-r border-border px-4 py-4 last:border-r-0">
              <b>{v}</b>
              <span>{l}</span>
            </div>
          ))}
        </div>
        <div className="h-[3px] bg-border" aria-hidden="true">
          <i className="block h-full bg-accent" style={{ width: `${p?.done ? 100 : total ? Math.min(100, ((p?.line ?? 0) / total) * 100) : 0}%` }} />
        </div>
        <div className="flex flex-wrap gap-x-8 gap-y-2 px-4 py-3 font-data text-[13px] text-muted" aria-live="polite">
          <span>
            Result hash <b className="font-normal text-ink">{p?.done ? p.hashHex : "—"}</b>
          </span>
          <span>
            Pinned by the tests <b className="font-normal text-ink">{f.hash}</b>
          </span>
          {p?.done && <span className={matches ? "text-accent" : "text-ink"}>{matches ? "✓ the same" : "✗ different"}</span>}
          {p?.done && s && (
            <span>
              wrong fills {n(s.executionsWrong)} · resynced levels {n(s.levelsResynced)} · {s.fullyAgreed ? "fully agreed" : "not fully agreed"}
            </span>
          )}
          {error && <span className="text-accent">Error: {error}</span>}
        </div>
      </div>
      <p className="mt-2 text-xs text-muted">
        The hash folds every venue result and the final book into one 64-bit value (FNV-1a over an explicit byte encoding),
        pinned in <a className="underline" href={`${BLOB}/tests/lobster_replay_test.cpp`} target="_blank" rel="noopener noreferrer">tests/lobster_replay_test.cpp</a>{" "}
        and checked on MSVC and GCC.
      </p>

      <div className="panel mt-8">
        <div className="panel-top">
          <span className="cap">Real Nasdaq data · LOBSTER&apos;s free samples, {samples.date}</span>
          <span className="cap">Measured; the files can&apos;t be shared</span>
        </div>
        <div className="overflow-x-auto">
          <table className="data-table min-w-[760px]">
            <thead>
              <tr>
                <th scope="col">Sample</th>
                <th scope="col">Messages</th>
                <th scope="col">Strict: rows</th>
                <th scope="col">Strict: fills</th>
                <th scope="col">Repair: rows off</th>
                <th scope="col">Repair: fills</th>
                <th scope="col">Not judged</th>
              </tr>
            </thead>
            <tbody>
              {samples.samples.map((x) => (
                <tr key={x.id}>
                  <td>
                    {x.id.split("·")[0]}, {x.levels} levels{x.hour ? ", first hour" : ""}
                  </td>
                  <td>{n(x.messages)}</td>
                  <td>{x.strictRows}</td>
                  <td>{x.strictFills}</td>
                  <td>{n(x.repairRowsDisagreeing)}</td>
                  <td className="text-accent">{x.repairFills}</td>
                  <td>{n(x.notJudged)}</td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      </div>
      <div className="mt-4 grid gap-6 text-sm leading-relaxed text-muted md:grid-cols-2">
        <p>
          <b className="font-medium text-ink">Strict</b> runs on its own book from the first row to the end, so one wrong
          guess stays until its price leaves view. <b className="font-medium text-ink">Repair</b> sets the book back from
          the file whenever a row disagrees, so every message is judged from the real book. Fills agreeing is the share
          of judged fills, against orders the replay knows, that hit the order LOBSTER names.
        </p>
        <p>
          <b className="font-medium text-ink">Generated streams.</b> Over {generated.windowed40.streams} more windowed
          streams of {n(generated.windowed40.messagesEach)} messages, every row and judged fill agrees in all{" "}
          {generated.windowed40.streams} ({generated.windowed40.fullyAgreed} in full). Over {generated.short480.streams}{" "}
          shorter ones, {n(generated.short480.rowsAgreed)} of {n(generated.short480.rows)} rows agree and{" "}
          {generated.short480.fillsWrong} fills don&apos;t, in {generated.short480.inStreams} streams.
        </p>
      </div>
      <ul className="mt-6 grid gap-3 text-sm leading-relaxed text-muted md:grid-cols-3">
        <li className="panel p-4">
          <b className="block font-medium text-ink">Queue position of unknown liquidity</b>
          Intel, Microsoft and SPY trade at a one-cent tick with deep queues of orders from before the file or out of
          view, in an order the data doesn&apos;t give.
        </li>
        <li className="panel p-4">
          <b className="block font-medium text-ink">Which order a lost cancel took</b>
          When a price comes back into view smaller than it left, the replay can&apos;t know which order was cancelled. A
          fill decided by that guess is set aside, never counted as agreeing.
        </li>
        <li className="panel p-4">
          <b className="block font-medium text-ink">The open</b>
          For {samples.open.tickers.slice(0, -1).join(", ")} and {samples.open.tickers.at(-1)} the first problem comes
          within {samples.open.seconds} seconds of 9:30, while pre-open orders are still being released.
        </li>
      </ul>
    </section>
  );
}
