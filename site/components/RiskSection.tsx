/**
 * components/RiskSection.tsx
 *
 * 03 Risk: a small venue of its own, so the limits can be moved freely. A market maker quotes around $100.00; the
 * visitor trades against it as YOU under the limits on the sliders. Moving a limit builds a fresh venue and
 * replays everything the visitor did under the new limits: the venue is a pure function of its inputs, so the
 * same actions always give the same answers.
 */

"use client";

import { useMemo, useState } from "react";
import { SectionHead } from "./Site";
import { describe } from "./BookSection";
import { useMarket } from "./MarketProvider";
import { type Engine, type FulcrumModule, type Limits, type NewOrder, must } from "@/lib/fulcrum";
import { money, n, px, signed } from "@/lib/format";

const MM = 1,
  FUND = 3,
  YOU = 9;
const WIDE: Limits = {
  maxOrderQuantity: 1_000_000,
  maxOrderNotional: 1e12,
  maxLong: 1e7,
  maxShort: 1e7,
  priceBandTicks: 2000,
  maxOrdersPerWindow: 1_000_000,
  rateWindow: 1,
  maxLoss: 1e12,
};

type Action =
  | { kind: "order"; label: string; order: Omit<NewOrder, "id" | "account">; burst?: number }
  | { kind: "kill"; on: boolean }
  | { kind: "markdown"; to: number };

interface Settings {
  maxOrder: number;
  position: number;
  band: number;
  perSecond: number;
  notionalDollars: number;
  lossDollars: number;
  policy: "CancelResting" | "CancelAggressor";
}

const DEFAULTS: Settings = { maxOrder: 1000, position: 3000, band: 50, perSecond: 5, notionalDollars: 200_000, lossDollars: 1500, policy: "CancelResting" };

interface Outcome {
  label: string;
  lines: string[];
  rejected: boolean;
}

/** Builds the venue from scratch and replays every action under `s`. */
function run(F: FulcrumModule, s: Settings, actions: Action[]) {
  const e = new F.Engine();
  try {
    return scenario(e, s, actions);
  } finally {
    e.delete();
  }
}

function scenario(e: Engine, s: Settings, actions: Action[]) {
  must(e.init({ referenceSeed: 10000, maxAbsPrice: 1_000_000, selfTradePolicy: s.policy }));
  must(e.registerAccount(MM, WIDE));
  must(e.registerAccount(FUND, WIDE));
  must(
    e.registerAccount(YOU, {
      maxOrderQuantity: s.maxOrder,
      maxOrderNotional: s.notionalDollars * 100,
      maxLong: s.position,
      maxShort: s.position,
      priceBandTicks: s.band,
      maxOrdersPerWindow: s.perSecond,
      rateWindow: 1_000_000_000,
      maxLoss: s.lossDollars * 100,
    }),
  );
  let id = 1,
    t = 0;
  const mmBids: number[] = [];
  for (let k = 1; k <= 5; k++) {
    mmBids.push(id);
    must(e.submit({ id: id++, account: MM, side: "buy", type: "limit", price: 10000 - k, quantity: 800 }, t));
    must(e.submit({ id: id++, account: MM, side: "sell", type: "limit", price: 10000 + k, quantity: 800 }, t));
  }
  const outcomes: Outcome[] = [];
  for (const a of actions) {
    t += 300_000_000; // 0.3 s between actions; a burst sends its orders together
    if (a.kind === "kill") {
      const r = must(e.kill(YOU, a.on));
      outcomes.push({
        label: a.on ? "Kill switch on" : "Kill switch off",
        lines: [a.on ? `Engaged: ${r.cancelled.length} resting order${r.cancelled.length === 1 ? "" : "s"} of yours cancelled.` : "Disengaged: new orders go through again."],
        rejected: false,
      });
      continue;
    }
    if (a.kind === "markdown") {
      // the market maker pulls its bids and two other accounts trade lower, which moves the last trade price:
      // the mark for everyone's P&L
      for (const b of mmBids) e.cancel(b, MM, t);
      must(e.submit({ id: id++, account: MM, side: "buy", type: "limit", price: a.to, quantity: 10 }, t));
      const r = must(e.submit({ id: id++, account: FUND, side: "sell", type: "limit", price: a.to, quantity: 10, tif: "IOC" }, t));
      const at = r.trades.length ? r.trades[r.trades.length - 1].price : null;
      const lines = [
        at === null
          ? "No trade happened, so the mark didn't move."
          : `The market maker pulls its bids; FUND sells 10, last at ${px(at)}: the last trade, and so the mark, is now ${px(at)}.`,
      ];
      if (r.killedAccounts.includes(YOU)) lines.push(`Your loss passed the limit: kill switch engaged, ${r.killCancelled.length} resting orders cancelled.`);
      else lines.push("Your loss is still inside the limit.");
      outcomes.push({ label: "Mark the price down", lines, rejected: false });
      continue;
    }
    const lines: string[] = [];
    let rejected = false;
    for (let b = 0; b < (a.burst ?? 1); b++) {
      const r = e.submit({ ...a.order, id: id++, account: YOU }, t);
      const text = describe(r, a.order.quantity);
      if (r.ok && r.status === "Rejected") rejected = true;
      lines.push((a.burst ? `#${b + 1}: ` : "") + text);
    }
    outcomes.push({ label: a.label, lines, rejected });
  }
  const acc = must(e.account(YOU));
  const state = must(e.state(1));
  return { outcomes, acc, last: state.lastTrade };
}

/** "3 steps; 1 rejected: PositionLimit" */
function summarize(outcomes: Outcome[]): string {
  const lines = outcomes.flatMap((o) => o.lines);
  const reasons = [...new Set(lines.flatMap((l) => /Rejected: (\w+)/.exec(l)?.[1] ?? []))];
  const rejected = lines.filter((l) => /Rejected: /.test(l)).length;
  return `${lines.length} ${lines.length === 1 ? "answer" : "answers"}; ${rejected ? `${rejected} rejected: ${reasons.join(", ")}` : "none rejected"}.`;
}

interface Preset {
  label: string;
  hint: string;
  actions: (s: Settings) => Action[];
}

const PRESETS: Preset[] = [
  { label: "Buy 4,000", hint: "order size", actions: () => [{ kind: "order", label: "Buy 4,000 at 100.01", order: { side: "buy", type: "limit", price: 10001, quantity: 4000 } }] },
  { label: "Sell 100 at 99.20", hint: "price band", actions: () => [{ kind: "order", label: "Sell 100 at 99.20", order: { side: "sell", type: "limit", price: 9920, quantity: 100 } }] },
  {
    label: "Bid 900 four times",
    hint: "position limit",
    actions: () =>
      [1, 2, 3, 4].map((k) => ({ kind: "order" as const, label: `Bid 900 at 99.90 (${k})`, order: { side: "buy" as const, type: "limit" as const, price: 9990, quantity: 900 } })),
  },
  { label: "Burst of 8", hint: "rate limit", actions: () => [{ kind: "order", label: "8 bids of 10 at once", order: { side: "buy", type: "limit", price: 9980, quantity: 10 }, burst: 8 }] },
  {
    label: "Buy 900, then mark down",
    hint: "loss limit",
    actions: () => [
      { kind: "order", label: "Buy 900 at market", order: { side: "buy", type: "market", quantity: 900 } },
      { kind: "markdown", to: 9800 },
      { kind: "order", label: "Bid 100 at 99.80", order: { side: "buy", type: "limit", price: 9980, quantity: 100 } },
    ],
  },
  {
    label: "Bid, then sell into it",
    hint: "self-trade",
    actions: () => [
      { kind: "order", label: "Bid 100 at 100.00", order: { side: "buy", type: "limit", price: 10000, quantity: 100 } },
      { kind: "order", label: "Sell 300 at 99.99", order: { side: "sell", type: "limit", price: 9999, quantity: 300 } },
    ],
  },
];

function Slider({ label, value, min, max, step, show, onChange }: { label: string; value: number; min: number; max: number; step: number; show: string; onChange: (v: number) => void }) {
  const id = `risk-${label.replace(/\W+/g, "-").toLowerCase()}`;
  return (
    <div className="flex flex-col gap-2">
      <div className="flex justify-between text-sm">
        <label htmlFor={id}>{label}</label>
        <span className="font-data">{show}</span>
      </div>
      <input
        id={id}
        type="range"
        min={min}
        max={max}
        step={step}
        value={value}
        style={{ ["--slider-fill" as string]: `${((value - min) / (max - min)) * 100}%` }}
        onChange={(e) => onChange(Number(e.target.value))}
      />
    </div>
  );
}

export default function RiskSection() {
  const { F } = useMarket();
  const [s, setS] = useState<Settings>(DEFAULTS);
  const [actions, setActions] = useState<Action[]>([]);
  const [result, failure] = useMemo(() => {
    if (!F) return [null, null] as const;
    try {
      return [run(F, s, actions), null] as const;
    } catch (e) {
      return [null, e instanceof Error ? e.message : String(e)] as const;
    }
  }, [F, s, actions]);
  // the switch shows the venue's state, which the loss limit can also turn on
  const killOn = result?.acc.killed ?? false;
  const set = (k: keyof Settings) => (v: number | string) => setS((x) => ({ ...x, [k]: v }));

  return (
    <section id="risk" className="scroll-mt-24" aria-labelledby="risk-h">
      <div id="risk-h">
        <SectionHead n="03" title="Risk">
          Every order passes the pre-trade checks before it can reach the book, in a fixed order, and the first failure
          is the reason given: never a silent drop. Each scenario below runs in a fresh venue of its own, with a market
          maker quoting around $100.00. Move a limit and the scenario runs again under it, with the same answers every time.
        </SectionHead>
      </div>
      <div className="panel mt-6">
        <div className="grid gap-x-8 gap-y-5 p-4 sm:grid-cols-2 xl:grid-cols-3">
          <Slider label="Max order size" value={s.maxOrder} min={100} max={5000} step={100} show={n(s.maxOrder)} onChange={set("maxOrder")} />
          <Slider label="Position limit, ±" value={s.position} min={500} max={10000} step={100} show={n(s.position)} onChange={set("position")} />
          <Slider label="Price band" value={s.band} min={5} max={200} step={5} show={`±${s.band} ticks`} onChange={set("band")} />
          <Slider label="Orders a second" value={s.perSecond} min={1} max={20} step={1} show={String(s.perSecond)} onChange={set("perSecond")} />
          <Slider
            label="Max order value"
            value={s.notionalDollars}
            min={10_000}
            max={500_000}
            step={10_000}
            show={`$${n(s.notionalDollars)}`}
            onChange={set("notionalDollars")}
          />
          <Slider label="Loss limit" value={s.lossDollars} min={100} max={5000} step={100} show={`$${n(s.lossDollars)}`} onChange={set("lossDollars")} />
        </div>
        <div className="flex flex-wrap items-center justify-between gap-4 border-t border-border px-4 py-3">
          <div className="flex items-center gap-3">
            <span className="text-sm">Kill switch</span>
            <button
              type="button"
              role="switch"
              aria-checked={killOn}
              aria-label="Your kill switch"
              className="switch"
              onClick={() => setActions((a) => [...a, { kind: "kill", on: !killOn }])}
            />
          </div>
          <div className="flex items-center gap-3">
            <span className="text-sm">Self-trade</span>
            <div className="seg" role="group" aria-label="Self-trade policy">
              {(["CancelResting", "CancelAggressor"] as const).map((p) => (
                <button key={p} type="button" aria-pressed={s.policy === p} onClick={() => set("policy")(p)}>
                  {p === "CancelResting" ? "cancel resting" : "cancel incoming"}
                </button>
              ))}
            </div>
          </div>
        </div>
        <div className="flex flex-wrap gap-2 border-t border-border px-4 py-3">
          {PRESETS.map((p) => (
            <button key={p.label} type="button" className="pill text-ink" disabled={!F} onClick={() => setActions(p.actions(s))}>
              {p.label}
              <span className="ml-2 text-muted">{p.hint}</span>
            </button>
          ))}
          <button type="button" className="hl ml-auto" onClick={() => setActions([])} disabled={!actions.length}>
            Start over
          </button>
        </div>
        {/* one line for screen readers, not the whole list: moving a slider rebuilds the list on every step */}
        <p className="sr-only" aria-live="polite">
          {failure ? `Error: ${failure}` : result && result.outcomes.length ? summarize(result.outcomes) : ""}
        </p>
        <div className="border-t border-border">
          {failure ? (
            <p className="px-4 py-4 text-sm text-accent">The scenario stopped with an error: {failure}</p>
          ) : result && result.outcomes.length ? (
            <ol className="rows">
              {result.outcomes.map((o, k) => (
                <li key={k} className="grid gap-1 px-4 py-3 sm:grid-cols-[14em_1fr]">
                  <b className={`font-medium ${o.rejected ? "text-accent" : ""}`}>{o.label}</b>
                  <div className="grid gap-0.5 font-data text-[13px] text-muted">
                    {o.lines.map((l, j) => (
                      <span key={j} className={l.startsWith("Rejected") || l.includes(": Rejected") ? "text-accent" : ""}>
                        {l}
                      </span>
                    ))}
                  </div>
                </li>
              ))}
            </ol>
          ) : (
            <p className="px-4 py-4 text-sm text-muted">{F ? "Pick a scenario above. Each one names the limit it tests." : "Loading the engine…"}</p>
          )}
        </div>
        {result && (
          <dl className="grid grid-cols-2 gap-x-6 gap-y-1 border-t border-border px-4 py-3 text-sm sm:grid-cols-4">
            <div>
              <dt className="cap">Your position</dt>
              <dd className="font-data">{signed(result.acc.position)}</dd>
            </div>
            <div>
              <dt className="cap">Open buy / sell</dt>
              <dd className="font-data">
                {n(result.acc.openBuy)} / {n(result.acc.openSell)}
              </dd>
            </div>
            <div>
              <dt className="cap">P&amp;L at {px(result.last ?? 10000)}</dt>
              <dd className="font-data">{money(result.acc.total)}</dd>
            </div>
            <div>
              <dt className="cap">Kill switch</dt>
              <dd className={`font-data ${result.acc.killed ? "text-accent" : ""}`}>{result.acc.killed ? "ON" : "off"}</dd>
            </div>
          </dl>
        )}
      </div>
      <p className="mt-3 text-xs text-muted">
        The position check counts open orders as if they all fill (the worst case). Cancels never go through risk, so an
        account can always pull its orders, even with the kill switch on.
      </p>
    </section>
  );
}
