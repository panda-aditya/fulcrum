/**
 * components/LiveAside.tsx
 *
 * The sticky aside: the live book's top, its counters, and every account's position and P&L, read from the venue
 * on each change. It is not announced to screen readers on every tick; the results of the visitor's own orders
 * are, where they are sent.
 */

"use client";

import { useMarket, useMarketVersion } from "./MarketProvider";
import { ACCOUNT_NAMES, LIVE_ACCOUNTS, YOU } from "@/lib/market";
import { money, n, px, signed } from "@/lib/format";

export default function LiveAside() {
  const { market, error } = useMarket();
  useMarketVersion(market);
  if (error) {
    return (
      <aside className="panel p-4 text-sm text-muted">
        The engine couldn&apos;t load in this browser ({error}). The rest of the page still reads.
      </aside>
    );
  }
  const s = market ? market.engine.state(1) : null;
  const st = s && s.ok ? s : null;
  const bid = st?.bids[0],
    ask = st?.asks[0];
  const you = market?.engine.account(YOU);
  return (
    <aside className="flex flex-col gap-4" aria-label="Live book">
      <div className="panel p-4">
        <p className={`cap live-dot ${market ? "on" : ""}`}>Live book · WebAssembly</p>
        <dl className="mt-3 grid grid-cols-[1fr_auto] gap-x-3 gap-y-2 text-sm">
          <dt className="text-muted">Best bid</dt>
          <dd className="font-data">{bid ? `${px(bid[0])} × ${n(bid[1])}` : "—"}</dd>
          <dt className="text-muted">Best ask</dt>
          <dd className="font-data">{ask ? `${px(ask[0])} × ${n(ask[1])}` : "—"}</dd>
          <dt className="text-muted">Spread</dt>
          <dd className="font-data">{bid && ask ? `${ask[0] - bid[0]} ticks` : "—"}</dd>
          <dt className="text-muted">Last trade</dt>
          <dd className="font-data text-accent">{st?.lastTrade != null ? px(st.lastTrade) : "—"}</dd>
          <dt className="text-muted">Trades</dt>
          <dd className="font-data">{market ? n(market.tradeCount) : "—"}</dd>
          <dt className="text-muted">Messages</dt>
          <dd className="font-data">{market ? n(market.messages) : "—"}</dd>
        </dl>
      </div>
      <div className="panel p-4">
        <p className="cap">Accounts · position · P&amp;L</p>
        <div className="mt-3 grid grid-cols-[3.5em_1fr_auto] items-center gap-x-3 gap-y-2 text-[13px]">
          {LIVE_ACCOUNTS.map((a) => {
            const acc = market?.engine.account(a);
            const p = acc && acc.ok ? acc : null;
            const w = p ? Math.min(50, (Math.abs(p.position) / 4000) * 50) : 0;
            return (
              <div key={a} className="contents">
                <span className={`font-data ${a === YOU ? "text-accent" : ""}`}>{ACCOUNT_NAMES[a]}</span>
                <span className="relative h-1 bg-border" aria-hidden="true">
                  <i
                    className={`absolute top-0 bottom-0 ${a === YOU ? "bg-accent" : "bg-ink"}`}
                    style={p && p.position < 0 ? { right: "50%", width: `${w}%` } : { left: "50%", width: `${w}%` }}
                  />
                </span>
                <span className="font-data text-right">
                  {p ? signed(p.position) : "—"}
                  <span className="ml-2 text-muted">{p ? money(p.total) : ""}</span>
                </span>
              </div>
            );
          })}
        </div>
        <dl className="mt-3 grid grid-cols-[1fr_auto] gap-x-3 gap-y-2 border-t border-border pt-3 text-sm">
          <dt className="text-muted">Your kill switch</dt>
          <dd className="font-data">{you && you.ok ? (you.killed ? "ON" : "off") : "—"}</dd>
          <dt className="text-muted">Your rejects</dt>
          <dd className="font-data">{market ? n(market.yourRejects) : "—"}</dd>
        </dl>
      </div>
      <p className="text-xs leading-relaxed text-muted">
        Fulcrum&apos;s own C++, compiled to WebAssembly: every book, trade and reject in sections 01 to 04 comes from
        the engine itself, and its replay ends on the hash the native tests pin. P&amp;L is marked at the last trade, in
        dollars at one cent a tick.
      </p>
    </aside>
  );
}
