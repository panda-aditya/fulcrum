/**
 * components/Hero.tsx
 *
 * The top of the page, written like an entry on adityapanda.dev: a sentence for a headline with the accent full
 * stop, a lede, chips with the figures that matter, and a picker for LOBSTER's eight free samples. Every figure
 * is the README's (data/samples.json, checked against it by scripts/check-figures.mjs).
 */

"use client";

import { useState } from "react";
import samples from "@/data/samples.json";
import { n } from "@/lib/format";

type Sample = (typeof samples.samples)[number];

const range = (key: "repairFills" | "strictFills") => {
  const v = samples.samples.map((s) => parseFloat(s[key]));
  return `${Math.min(...v).toFixed(1)}–${Math.max(...v).toFixed(1)}%`;
};

export default function Hero() {
  // opens on Alphabet (GOOG): a full day at 10 levels
  const [k, setK] = useState(() => Math.max(0, samples.samples.findIndex((x) => x.id === "GOOG")));
  const s: Sample = samples.samples[k];
  const ticker = s.id.split("·")[0];
  return (
    <section className="relative mx-auto w-full max-w-[1440px] px-[var(--pad)] pb-14 pt-20 sm:pt-28" aria-labelledby="headline">
      <p className="kick">
        <span>
          <span className="n">Fulcrum</span> · {ticker} · {samples.date} · {s.levels} levels{s.hour ? " · first hour" : ""}
        </span>
      </p>
      <h1 id="headline" className="display mt-5 max-w-[20ch] text-[clamp(44px,6.6vw,104px)]">
        On {s.name}, {s.repairFills} of the fills Fulcrum could judge hit Nasdaq&apos;s order<b>.</b>
      </h1>
      <p className="mt-6 max-w-[62ch] text-[clamp(16px,1.3vw,20px)] leading-normal">
        Fulcrum replayed {n(s.messages)} of Nasdaq&apos;s order messages for {ticker}, as LOBSTER records them, through
        its own venue, letting its matching engine decide every fill. The book was checked against LOBSTER&apos;s{" "}
        {s.levels}-level book after each message and reset to it when a row disagreed, which happened {n(s.repairRowsDisagreeing)}{" "}
        {s.repairRowsDisagreeing === 1 ? "time" : "times"}.{" "}
        <span className="text-muted">
          Judged means a fill against an order the replay knows; {n(s.notJudged)} fills decided by a guess were set
          aside.
        </span>
      </p>
      <ul className="chips mt-7" aria-label="Figures for this sample">
        <li className="hi">{s.repairFills} of judged fills · repair</li>
        <li>{n(s.messages)} messages</li>
        <li>{n(s.repairRowsDisagreeing)} rows disagreeing</li>
        <li>{n(s.notJudged)} fills not judged</li>
        <li>Strict: {s.strictFills} of fills, {s.strictRows} of rows</li>
        <li>
          All eight: {range("repairFills")} repair, {range("strictFills")} strict
        </li>
      </ul>
      <div role="group" aria-labelledby="sample-label" className="mt-7 flex flex-wrap items-center gap-2">
        <span id="sample-label" className="mr-2 font-data text-xs uppercase tracking-[0.08em] text-muted">
          Sample
        </span>
        {samples.samples.map((x, i) => (
          <button key={x.id} type="button" aria-pressed={i === k} onClick={() => setK(i)} className="pill min-h-11 px-3.5">
            {x.id}
          </button>
        ))}
      </div>
      <p className="mt-5 text-xs text-muted">
        Data: LOBSTER&apos;s free samples (
        <a className="underline" href="https://lobsterdata.com/info/DataSamples.php" target="_blank" rel="noopener noreferrer">
          lobsterdata.com
        </a>
        ), not included here. The figures are measured; the files can&apos;t be shared.
      </p>
    </section>
  );
}
