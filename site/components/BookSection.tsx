/**
 * components/BookSection.tsx
 *
 * 01 The book: the live venue's depth as a pin field, one pin per resting order, and an order ticket that sends
 * the visitor's orders into the same book as account YOU. Clicking a level lists its queue in priority order.
 */

"use client";

import { useMemo, useState } from "react";
import PinChart from "./PinChart";
import { SectionHead } from "./Site";
import { useMarket, useMarketVersion } from "./MarketProvider";
import { DEPTH_LEVELS, depthColumn, depthShape } from "@/lib/pins/shapes";
import { depthOf, type LevelView, YOU } from "@/lib/market";
import { REASONS, n, parseCents, parseShares, px } from "@/lib/format";
import type { Ok, Side, VenueResult } from "@/lib/fulcrum";

type Tif = "GTC" | "IOC" | "FOK";

/** The venue's answer in a sentence. */
export function describe(r: Ok<VenueResult>, quantity: number, mine = true): string {
  if (!r.ok) return `Refused: ${r.message}`;
  if (r.status === "Rejected") return `Rejected: ${r.reason}. ${REASONS[r.reason ?? ""] ?? ""}`;
  if (r.status === "FokUnfilled") return "Fill-or-kill: not enough at that price or better, so nothing traded and the book is untouched.";
  if (r.status === "UnknownOrder") return "That order isn't resting any more.";
  if (r.status === "NotOwner") return "That order belongs to another account.";
  if (r.status === "Halted") return "The venue is halted.";
  const filled = r.trades.reduce((a, t) => a + t.quantity, 0);
  const parts: string[] = [];
  if (filled) {
    const levels = new Map<number, number>();
    for (const t of r.trades) levels.set(t.price, (levels.get(t.price) ?? 0) + t.quantity);
    parts.push(
      `Filled ${n(filled)} in ${r.trades.length} trade${r.trades.length > 1 ? "s" : ""}: ${[...levels].map(([p, q]) => `${n(q)} at ${px(p)}`).join(", ")}`,
    );
  } else parts.push("Nothing crossed");
  if (r.resting) parts.push(`${n(r.resting)} rests on the book`);
  const dropped = quantity - filled - r.resting - r.aggressorCancelled;
  if (dropped > 0 && mine) parts.push(`${n(dropped)} cancelled (immediate-or-cancel)`);
  if (r.selfTradeCancelled.length) parts.push(`self-trade prevention cancelled ${r.selfTradeCancelled.length} of your resting orders`);
  if (r.aggressorCancelled) parts.push(`${n(r.aggressorCancelled)} dropped to avoid trading with yourself`);
  return parts.join("; ") + ".";
}

function Seg<T extends string>({ label, value, options, onChange }: { label: string; value: T; options: T[]; onChange: (v: T) => void }) {
  return (
    <div className="flex flex-col gap-1.5">
      <span className="cap text-[11px]">{label}</span>
      <div className="seg" role="group" aria-label={label}>
        {options.map((o) => (
          <button key={o} type="button" aria-pressed={o === value} onClick={() => onChange(o)}>
            {o}
          </button>
        ))}
      </div>
    </div>
  );
}

type Pick = (side: Side, price: number) => void;

/** The depth without WebGL: each level a button that opens its queue. */
function FlatLadder({ bids, asks, onPick }: { bids: LevelView[]; asks: LevelView[]; onPick: Pick }) {
  const rows = 8;
  const max = Math.max(1, ...[...bids, ...asks].slice(0).map((l) => l.orders.reduce((a, o) => a + o.quantity, 0)));
  const row = (l: LevelView | undefined, side: Side) => {
    if (!l) return <div className="h-7" />;
    const total = l.orders.reduce((a, o) => a + o.quantity, 0);
    return (
      <button
        type="button"
        onClick={() => onPick(side, l.price)}
        aria-label={`${side === "buy" ? "Bid" : "Ask"} ${px(l.price)}, ${n(total)} shares: show the queue`}
        className={`relative flex h-7 w-full items-center justify-between px-3 font-data text-[13px] hover:text-accent ${side === "sell" ? "flex-row-reverse" : ""}`}
      >
        <span
          className={`absolute top-1 bottom-1 ${side === "buy" ? "right-0 bg-ink/15" : "left-0 bg-[#7d93a8]/25"}`}
          style={{ width: `${(total / max) * 100}%` }}
        />
        <span className="relative">{n(total)}</span>
        <span className="relative">{px(l.price)}</span>
      </button>
    );
  };
  return (
    <div className="grid grid-cols-2 gap-6 p-4" style={{ minHeight: 300 }}>
      <div>
        <p className="cap mb-2">Bids</p>
        {Array.from({ length: rows }, (_, k) => <div key={k}>{row(bids[k], "buy")}</div>)}
      </div>
      <div>
        <p className="cap mb-2 text-right">Asks</p>
        {Array.from({ length: rows }, (_, k) => <div key={k}>{row(asks[k], "sell")}</div>)}
      </div>
    </div>
  );
}

/** The depth as a table for screen readers, present whether or not the 3D view is showing. */
function DepthTable({ bids, asks }: { bids: LevelView[]; asks: LevelView[] }) {
  const rows = [...[...bids].reverse().map((l) => ["Bid", l] as const), ...asks.map((l) => ["Ask", l] as const)].filter(([, l]) => l.orders.length);
  return (
    <table className="sr-only">
      <caption>Live depth, best prices in the middle</caption>
      <thead>
        <tr>
          <th scope="col">Side</th>
          <th scope="col">Price</th>
          <th scope="col">Orders</th>
          <th scope="col">Shares</th>
        </tr>
      </thead>
      <tbody>
        {rows.map(([side, l]) => (
          <tr key={`${side}${l.price}`}>
            <td>{side}</td>
            <td>{px(l.price)}</td>
            <td>{l.orders.length}</td>
            <td>{n(l.orders.reduce((a, o) => a + o.quantity, 0))}</td>
          </tr>
        ))}
      </tbody>
    </table>
  );
}

export default function BookSection() {
  const { market, playing, setPlaying, speed, setSpeed, step } = useMarket();
  const version = useMarketVersion(market);
  const [side, setSide] = useState<"Buy" | "Sell">("Buy");
  const [type, setType] = useState<"Limit" | "Market">("Limit");
  const [tif, setTif] = useState<Tif>("GTC");
  const [price, setPrice] = useState("");
  const [qty, setQty] = useState("300");
  const [result, setResult] = useState<string>("");
  const [mine, setMine] = useState<{ id: number; side: Side; price: number }[]>([]);
  const [picked, setPicked] = useState<{ side: Side; price: number } | null>(null);

  // `version` changes whenever the venue does: the engine is mutable, so it is the signal to read it again
  // eslint-disable-next-line react-hooks/exhaustive-deps
  const depth = useMemo(() => (market ? depthOf(market.engine, DEPTH_LEVELS) : { bids: [], asks: [] }), [market, version]);
  const shape = useMemo(
    () => (market ? depthShape({ bids: depth.bids, asks: depth.asks, flashes: market.takeFlashes() }) : null),
    // the flashes are taken once per version
    // eslint-disable-next-line react-hooks/exhaustive-deps
    [depth],
  );
  const bestBid = depth.bids[0]?.price,
    bestAsk = depth.asks[0]?.price;
  const pricePlaceholder = side === "Buy" ? px(bestAsk ?? 10000) : px(bestBid ?? 10000);

  function send() {
    if (!market) return;
    const q = parseShares(qty);
    const p = type === "Market" ? undefined : parseCents(price || pricePlaceholder);
    if (q === null) return setResult("Quantity is a whole number of shares, like 300.");
    if (p === null) return setResult("Prices are dollars and whole cents, like 100.05.");
    const { id, result: r } = market.send({
      side: side === "Buy" ? "buy" : "sell",
      type: type === "Limit" ? "limit" : "market",
      ...(p === undefined ? {} : { price: p }),
      quantity: q,
      tif,
    });
    setResult(describe(r, q));
    if (r.ok && r.resting > 0 && p !== undefined) setMine((m) => [...m, { id, side: side === "Buy" ? "buy" : "sell", price: p }]);
  }

  const resting = market
    ? mine
        .map((o) => {
          const r = market.engine.order(o.id);
          return r.ok && r.resting ? { ...o, quantity: r.quantity ?? 0 } : null;
        })
        .filter((o): o is { id: number; side: Side; price: number; quantity: number } => o !== null)
    : [];

  const queue = picked && market ? market.engine.queue(picked.side, picked.price) : null;

  return (
    <section id="book" className="scroll-mt-24" aria-labelledby="book-h">
      <div id="book-h">
        <SectionHead n="01" title="The book">
          A live limit order book: one Fulcrum venue running in this page, fed by the repository&apos;s seeded order
          generator (three accounts sending orders at random prices around $100.00; the same seed gives the same stream
          every visit, though not the same as a native build, whose standard library draws the random numbers
          differently). Each pin is one resting order:
          columns are prices a cent apart, bids left and asks right, and each queue runs from its front, nearest you, to the back.
          Your orders glow; a level that just traded flashes. Send your own below.
        </SectionHead>
      </div>
      <div className="panel mt-6">
        <div className="panel-top">
          <span className="cap">Depth · {DEPTH_LEVELS} ticks a side · one pin per order · front of each queue nearest</span>
          <div className="flex flex-wrap items-center gap-1.5">
            <button type="button" className="pill" aria-pressed={playing} onClick={() => setPlaying(!playing)} disabled={!market}>
              {playing ? "Pause" : "Play"}
            </button>
            <button type="button" className="pill" onClick={step} disabled={!market}>
              Step
            </button>
            {[1, 4, 16].map((s) => (
              <button key={s} type="button" className="pill" aria-pressed={speed === s} onClick={() => setSpeed(s)}>
                {s}×
              </button>
            ))}
          </div>
        </div>
        <div className="px-2 pt-2">
          {market ? (
            <PinChart
              shape={shape}
              name="Live depth"
              height="clamp(340px, 44vh, 500px)"
              fallback={<FlatLadder bids={depth.bids} asks={depth.asks} onPick={(s, p) => setPicked({ side: s, price: p })} />}
              onPick={(i) => {
                const c = depthColumn(i);
                const l = c && (c.side === "buy" ? depth.bids : depth.asks)[c.k];
                if (c && l) setPicked({ side: c.side, price: l.price });
              }}
            />
          ) : (
            <div className="grid h-[340px] place-items-center text-sm text-muted">Loading the engine…</div>
          )}
          {market && <DepthTable bids={depth.bids} asks={depth.asks} />}
          <div className="flex flex-wrap items-center gap-3 px-2 pb-3 text-xs text-muted">
            <span>Click a level to list its queue in priority order, or pick one:</span>
            <select
              className="field-input w-auto py-1 text-xs"
              aria-label="Show the queue at a price level"
              value={picked ? `${picked.side}:${picked.price}` : ""}
              disabled={!market}
              onChange={(e) => {
                const [s, p] = e.target.value.split(":");
                setPicked(s ? { side: s as Side, price: Number(p) } : null);
              }}
            >
              <option value="">Price level…</option>
              {[...[...depth.bids].reverse().map((l) => ["buy", l] as const), ...depth.asks.map((l) => ["sell", l] as const)]
                .filter(([, l]) => l.orders.length)
                .map(([s, l]) => (
                  <option key={`${s}:${l.price}`} value={`${s}:${l.price}`}>
                    {s === "buy" ? "Bid" : "Ask"} {px(l.price)} · {l.orders.length} orders
                  </option>
                ))}
            </select>
          </div>
        </div>
        {queue && queue.ok && picked && (
          <div className="border-t border-border px-4 py-3">
            <div className="flex items-center justify-between">
              <p className="cap">
                Queue at {picked.side === "buy" ? "bid" : "ask"} {px(picked.price)} · front first
              </p>
              <button type="button" className="hl" onClick={() => setPicked(null)}>
                Close
              </button>
            </div>
            {queue.orders.length ? (
              <ol className="mt-2 grid gap-1 font-data text-[13px] sm:grid-cols-2">
                {queue.orders.map((o, k) => (
                  <li key={o.id} className={o.account === YOU ? "text-accent" : ""}>
                    {k + 1}. order #{o.id >= 1e9 ? `Y${o.id - 1e9}` : o.id} · {n(o.quantity)} shares · seq {o.seq} ·{" "}
                    {o.account === YOU ? "YOU" : ["", "MM", "HFT", "FUND"][o.account]}
                  </li>
                ))}
              </ol>
            ) : (
              <p className="mt-2 text-sm text-muted">Nothing rests there now.</p>
            )}
            <p className="mt-2 text-xs text-muted">
              Priority is price, then arrival sequence number: never a clock, so a replay of the same messages gives the
              same queue.
            </p>
          </div>
        )}
        <form
          className="flex flex-wrap items-end gap-3 border-t border-border px-4 py-4"
          onSubmit={(e) => {
            e.preventDefault();
            send();
          }}
        >
          <Seg label="Side" value={side} options={["Buy", "Sell"]} onChange={setSide} />
          <Seg label="Type" value={type} options={["Limit", "Market"]} onChange={setType} />
          <Seg label="Time in force" value={tif} options={["GTC", "IOC", "FOK"]} onChange={setTif} />
          <label className="flex flex-col gap-1.5">
            <span className="cap text-[11px]">Price</span>
            <input
              className="field-input"
              inputMode="decimal"
              value={price}
              placeholder={pricePlaceholder}
              disabled={type === "Market"}
              onChange={(e) => setPrice(e.target.value)}
            />
          </label>
          <label className="flex flex-col gap-1.5">
            <span className="cap text-[11px]">Quantity</span>
            <input className="field-input" inputMode="numeric" value={qty} onChange={(e) => setQty(e.target.value)} />
          </label>
          <button type="submit" className="send" disabled={!market}>
            Send order
          </button>
        </form>
        <p className="min-h-[3em] px-4 pb-4 font-data text-[13px] text-muted" aria-live="polite">
          {result ? <span className="text-ink">{result}</span> : "Prices are whole cents: the engine works in integer ticks and never compares prices as floating point."}
        </p>
        {resting.length > 0 && (
          <div className="border-t border-border px-4 py-3">
            <p className="cap">Your resting orders</p>
            <ul className="mt-2 flex flex-wrap gap-2">
              {resting.map((o) => (
                <li key={o.id} className="pill gap-2 text-accent">
                  {o.side} {n(o.quantity)} @ {px(o.price)}
                  <button
                    type="button"
                    className="text-muted hover:text-ink"
                    aria-label={`Cancel your ${o.side} at ${px(o.price)}`}
                    onClick={() => {
                      const r = market?.cancel(o.id);
                      if (r) setResult(r.ok ? (r.status === "Accepted" ? `Cancelled your ${o.side} at ${px(o.price)}.` : describe(r, 0)) : `Refused: ${r.message}`);
                    }}
                  >
                    ✕
                  </button>
                </li>
              ))}
            </ul>
          </div>
        )}
      </div>
    </section>
  );
}
