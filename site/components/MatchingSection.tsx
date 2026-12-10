/**
 * components/MatchingSection.tsx
 *
 * 02 Matching: the rules, each run on the live book in one click, and the tape of trades. Every outcome is the
 * venue's; the page only picks the order to send and reads back what happened.
 */

"use client";

import { useState } from "react";
import { SectionHead } from "./Site";
import { describe } from "./BookSection";
import { useMarket, useMarketVersion } from "./MarketProvider";
import { ACCOUNT_NAMES, YOU } from "@/lib/market";
import { n, px } from "@/lib/format";
import { must, type Ok, type VenueResult } from "@/lib/fulcrum";
import type { LiveMarket } from "@/lib/market";

interface Example {
  title: string;
  what: string;
  run: (m: LiveMarket) => string[];
}

const position = (m: LiveMarket, side: "buy" | "sell", price: number, id: number) => {
  const q = must(m.engine.queue(side, price)).orders;
  const k = q.findIndex((o) => o.id === id);
  return k < 0 ? "not resting" : `${k + 1} of ${q.length} in the queue`;
};

const EXAMPLES: Example[] = [
  {
    title: "Market order",
    what: "Buys 1,200 at market: it walks the asks best first, each fill at the resting order's price.",
    run: (m) => [describe(m.send({ side: "buy", type: "market", quantity: 1200 }).result, 1200)],
  },
  {
    title: "Immediate or cancel",
    what: "Buys at the best ask, 500 more than rests there: it takes the level and the rest is cancelled, never rests.",
    run: (m) => {
      const s = must(m.engine.state(1));
      if (!s.asks[0]) return ["No asks to trade against right now."];
      const [p, q] = s.asks[0];
      return [describe(m.send({ side: "buy", type: "limit", price: p, quantity: q + 500, tif: "IOC" }).result, q + 500)];
    },
  },
  {
    title: "Fill or kill",
    what: "Asks for more than the book holds at its limit: refused whole, checked before any trade, the book untouched.",
    run: (m) => {
      const before = JSON.stringify(must(m.engine.state(50)));
      const s = must(m.engine.state(1));
      if (!s.asks[0]) return ["No asks to trade against right now."];
      const [p, q] = s.asks[0];
      const out = describe(m.send({ side: "buy", type: "limit", price: p, quantity: q + 100, tif: "FOK" }).result, q + 100);
      const same = before === JSON.stringify(must(m.engine.state(50)));
      return [out, same ? "The book after: the same, level for level." : "The book changed (it shouldn't have)."];
    },
  },
  {
    title: "Replace and priority",
    what: "Sends two bids, A then B, at the best bid. Cutting A keeps its place ahead of B; adding to A sends it behind B; a new price puts it at the back of that level.",
    run: (m) => {
      const s = must(m.engine.state(1));
      if (!s.bids[0]) return ["No bids to join right now."];
      const p = s.bids[0][0];
      const a = m.send({ side: "buy", type: "limit", price: p, quantity: 200 });
      const b = m.send({ side: "buy", type: "limit", price: p, quantity: 100 });
      const rested = (r: typeof a.result) => r.ok && r.status === "Accepted" && r.resting > 0;
      if (!rested(a.result) || !rested(b.result)) {
        m.cancel(a.id);
        m.cancel(b.id);
        const refused = [a.result, b.result].find((r) => !r.ok || r.status !== "Accepted");
        return [refused ? describe(refused, 200) : "The bid traded away before both orders could rest; try again."];
      }
      const where = () => `A ${position(m, "buy", p, a.id)}, B ${position(m, "buy", p, b.id)}`;
      const out = [`A (200) then B (100) join the bid at ${px(p)}: ${where()}.`];
      // every step reports the venue's answer if it wasn't accepted, and the example stops there
      const steps: [() => Ok<VenueResult>, () => string][] = [
        [() => m.reduce(a.id, 100), () => `Cut A to 100: ${where()}. A smaller order keeps its place.`],
        [() => m.replace(a.id, p, 300), () => `Raise A to 300: ${where()}. More size goes to the back.`],
        [() => m.replace(a.id, p - 1, 300), () => `Move A to ${px(p - 1)}: A ${position(m, "buy", p - 1, a.id)}. A new price is a new place.`],
      ];
      for (const [act, text] of steps) {
        const r = act();
        if (!r.ok || r.status !== "Accepted") {
          out.push(describe(r, 300));
          break;
        }
        out.push(text());
      }
      m.cancel(a.id);
      m.cancel(b.id);
      out.push("Then both cancelled.");
      return out;
    },
  },
  {
    title: "Self-trade prevention",
    what: "You rest a bid, then sell into it: the venue never trades you with yourself, it cancels your resting bid and fills the sell elsewhere.",
    run: (m) => {
      const s = must(m.engine.state(1));
      if (!s.bids[0] || !s.asks[0]) return ["The book needs both sides; try again in a moment."];
      const bid = s.bids[0][0];
      // a tick better than the best bid, where the spread allows, so your bid is first in line
      const p = s.asks[0][0] - bid >= 2 ? bid + 1 : bid;
      const { id } = m.send({ side: "buy", type: "limit", price: p, quantity: 100 });
      const out = [`Your bid: 100 at ${px(p)}, ${position(m, "buy", p, id)}.`];
      const r = m.send({ side: "sell", type: "limit", price: bid, quantity: 100, tif: "IOC" }).result;
      out.push(`Your sell of 100 down to ${px(bid)}: ${describe(r, 100)}`);
      const still = must(m.engine.order(id)).resting;
      out.push(still ? "Your bid is still resting." : "Your bid is gone: cancelled by self-trade prevention, not traded.");
      return out;
    },
  },
];

export default function MatchingSection() {
  const { market } = useMarket();
  useMarketVersion(market);
  const [out, setOut] = useState<{ title: string; lines: string[] } | null>(null);
  return (
    <section id="matching" className="scroll-mt-24" aria-labelledby="matching-h">
      <div id="matching-h">
        <SectionHead n="02" title="Matching">
          Price first, then time. A trade executes at the resting order&apos;s price, walks the queue in arrival order, and
          moves to the next level only when one is empty. Each rule below runs on the live book in one click; your orders
          go in as account YOU.
        </SectionHead>
      </div>
      <div className="mt-6 grid gap-3 sm:grid-cols-2 xl:grid-cols-3">
        {EXAMPLES.map((e) => (
          <div key={e.title} className="panel flex flex-col gap-3 p-4">
            <h3 className="text-lg font-medium tracking-[-0.01em]">{e.title}</h3>
            <p className="flex-1 text-sm leading-relaxed text-muted">{e.what}</p>
            <button
              type="button"
              className="pill self-start text-ink"
              disabled={!market}
              onClick={() => market && setOut({ title: e.title, lines: e.run(market) })}
            >
              Run on the book
            </button>
          </div>
        ))}
      </div>
      <div className="panel mt-3 min-h-[4.5em] px-4 py-3" aria-live="polite">
        {out ? (
          <>
            <p className="cap">{out.title}</p>
            <ul className="mt-2 grid gap-1 font-data text-[13px]">
              {out.lines.map((l, k) => (
                <li key={k}>{l}</li>
              ))}
            </ul>
          </>
        ) : (
          <p className="text-sm text-muted">The venue&apos;s answer shows here.</p>
        )}
      </div>
      <div className="panel mt-3">
        <div className="panel-top">
          <span className="cap">Tape · newest first</span>
          <span className="cap">price is always the resting order&apos;s</span>
        </div>
        <table className="data-table">
          <thead>
            <tr>
              <th scope="col">Trade seq</th>
              <th scope="col">Aggressor</th>
              <th scope="col">Price</th>
              <th scope="col">Shares</th>
              <th scope="col">Resting order</th>
            </tr>
          </thead>
          <tbody>
            {(market?.tape ?? []).slice(0, 8).map((t) => (
              <tr key={t.seq} className={t.aggressorAccount === YOU || t.restingAccount === YOU ? "sel" : ""}>
                <td className="font-data">{t.seq}</td>
                <td>
                  {t.side} · {ACCOUNT_NAMES[t.aggressorAccount]}
                </td>
                <td>{px(t.price)}</td>
                <td>{n(t.quantity)}</td>
                <td>
                  #{t.resting >= 1e9 ? `Y${t.resting - 1e9}` : t.resting} · {ACCOUNT_NAMES[t.restingAccount]}
                </td>
              </tr>
            ))}
          </tbody>
        </table>
      </div>
    </section>
  );
}
