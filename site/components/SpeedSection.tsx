/**
 * components/SpeedSection.tsx
 *
 * 05 Speed: the native benchmark's percentiles as a pin field (README, Performance), the fill-or-kill fix before
 * and after, and, kept apart and labelled as such, a rough timing of the WebAssembly build in this browser.
 */

"use client";

import { useMemo, useState } from "react";
import PinChart from "./PinChart";
import { SectionHead, TREE } from "./Site";
import { useMarket } from "./MarketProvider";
import { latencyShape } from "@/lib/pins/shapes";
import { n, ns } from "@/lib/format";
import { type Engine, type Generator, must } from "@/lib/fulcrum";
import latency from "@/data/latency.json";

type Compiler = keyof typeof latency.compilers;

export default function SpeedSection() {
  const { F } = useMarket();
  const [cc, setCc] = useState<Compiler>("msvc");
  const rows = latency.compilers[cc].rows;
  const shape = useMemo(() => latencyShape(rows, latency.percentiles), [rows]);
  const [browser, setBrowser] = useState<string | null>(null);

  function timeInBrowser() {
    if (!F) return;
    const e = new F.Engine();
    const g = new F.Generator();
    try {
      setBrowser(timeWith(e, g));
    } catch (err) {
      setBrowser(`couldn't time it: ${err instanceof Error ? err.message : String(err)}`);
    } finally {
      e.delete();
      g.delete();
    }
  }

  function timeWith(e: Engine, g: Generator): string {
    must(e.init({ referenceSeed: 10000, maxAbsPrice: 1_000_000 }));
    const wide = { maxOrderQuantity: 1e6, maxOrderNotional: 1e12, maxLong: 1e8, maxShort: 1e8, priceBandTicks: 1000, maxOrdersPerWindow: 1e6, rateWindow: 1, maxLoss: 1e12 };
    for (const a of [1, 2, 3]) must(e.registerAccount(a, wide));
    must(g.init({ mid: 10000, band: 20, minQuantity: 1, maxQuantity: 400, meanInterarrival: 0.001, cancelProbability: 0.3, seed: 1, accounts: 3 }));
    const events = Array.from({ length: 50_000 }, () => must(g.next()));
    const t0 = performance.now();
    for (const ev of events) {
      if (ev.type === "add") e.submit({ id: ev.id, account: ev.account, side: ev.side, type: "limit", price: ev.price, quantity: ev.quantity }, ev.time);
      else e.cancel(ev.id, ev.account, ev.time);
    }
    const ms = performance.now() - t0;
    return `${Math.round(events.length / (ms / 1000)).toLocaleString("en-US")} venue calls a second (${events.length.toLocaleString("en-US")} in ${ms.toFixed(0)} ms)`;
  }

  return (
    <section id="speed" className="scroll-mt-24" aria-labelledby="speed-h">
      <div id="speed-h">
        <SectionHead n="05" title="Speed">
          Every call into the book, the engine or the venue, timed on one thread over {n(latency.method.messages)} seeded
          messages after {n(latency.method.warmup)} of warmup; each figure is the median of {latency.method.repeats} runs.
          These are service times inside the process, not wire-to-wire, and each includes about {latency.method.timerNs} ns
          of timer overhead. Native builds on an {latency.method.cpu} laptop.
        </SectionHead>
      </div>
      <div className="panel mt-6">
        <div className="panel-top">
          <span className="cap">Latency per call · log scale · {latency.compilers[cc].label}</span>
          <div className="seg" role="group" aria-label="Compiler">
            {(Object.keys(latency.compilers) as Compiler[]).map((k) => (
              <button key={k} type="button" aria-pressed={cc === k} onClick={() => setCc(k)}>
                {k === "msvc" ? "MSVC" : "GCC 15"}
              </button>
            ))}
          </div>
        </div>
        <div className="px-2 pt-2">
          <PinChart shape={shape} name="Latency" height="clamp(320px, 40vh, 460px)" fallback={<div className="h-2" />} />
        </div>
        <div className="overflow-x-auto border-t border-border">
          <table className="data-table min-w-[640px]">
            <caption className="sr-only">Latency per call by workload and percentile, {latency.compilers[cc].label}</caption>
            <thead>
              <tr>
                <th scope="col">Workload</th>
                <th scope="col">Throughput</th>
                {latency.percentiles.map((p) => (
                  <th key={p} scope="col">
                    {p}
                  </th>
                ))}
              </tr>
            </thead>
            <tbody>
              {rows.map((r) => (
                <tr key={r.workload}>
                  <td>
                    <span className="font-data">{r.workload}</span> <span className="text-muted">· {r.drives}</span>
                  </td>
                  <td>{r.throughput}/s</td>
                  {r.ns.map((x, k) => (
                    <td key={k}>{ns(x)}</td>
                  ))}
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      </div>
      <div className="mt-3 grid gap-3 md:grid-cols-2">
        <div className="panel p-5">
          <p className="cap">Fill-or-kill, before</p>
          <p className="mt-2 text-sm text-muted">The check that decides whether a fill-or-kill can fill added up every resting order on the far side first.</p>
          <p className="mt-4 text-[40px] font-medium leading-none tracking-[-0.03em]">
            {latency.fok.before.throughput}
            <span className="cap ml-3">calls/s · P50 {latency.fok.before.p50}</span>
          </p>
        </div>
        <div className="panel p-5" style={{ borderColor: "var(--color-accent)" }}>
          <p className="cap">After</p>
          <p className="mt-2 text-sm text-muted">It walks orders best first and stops once the answer is known. Every replay and benchmark hash is unchanged.</p>
          <p className="mt-4 text-[40px] font-medium leading-none tracking-[-0.03em] text-accent">
            {latency.fok.after.throughput}
            <span className="cap ml-3">calls/s · P50 {latency.fok.after.p50}</span>
          </p>
        </div>
      </div>
      <div className="panel mt-3 flex flex-wrap items-center justify-between gap-3 px-4 py-3">
        <p className="text-sm text-muted">
          <b className="font-medium text-ink">In this browser</b>, the WebAssembly build through its JavaScript bindings:{" "}
          <span className="font-data text-ink" aria-live="polite">
            {browser ?? "not measured yet"}
          </span>
          . Not comparable with the native figures: every call crosses into WebAssembly and back.
        </p>
        <button type="button" className="pill text-ink" disabled={!F} onClick={timeInBrowser}>
          Time it here
        </button>
      </div>
      <p className="mt-2 text-xs text-muted">
        Full tables, machine details and paired before/after runs:{" "}
        <a className="underline" href={`${TREE}/bench/results`} target="_blank" rel="noopener noreferrer">
          bench/results
        </a>
        .
      </p>
    </section>
  );
}
