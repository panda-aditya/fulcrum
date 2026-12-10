/**
 * lib/market.ts
 *
 * The live book: one Fulcrum venue in WebAssembly, fed by Fulcrum's seeded order generator (orders arriving at
 * random prices around a fixed mid, from three accounts), with the visitor trading in it as a fourth account.
 * Everything here goes through the venue: risk, matching and positions are the engine's, not the page's.
 */

import { type Engine, type FulcrumModule, type Generator, type Limits, type NewOrder, type Ok, type Side, type Trade, type VenueResult, must } from "./fulcrum";

export const YOU = 9;
export const ACCOUNT_NAMES: Record<number, string> = { 1: "MM", 2: "HFT", 3: "FUND", [YOU]: "YOU" };
export const LIVE_ACCOUNTS = [1, 2, 3, YOU];
export const MID = 10000; // $100.00 in cents
export const SEED = 7;

const WIDE: Limits = {
  maxOrderQuantity: 1_000_000,
  maxOrderNotional: 1e12,
  maxLong: 1e8,
  maxShort: 1e8,
  priceBandTicks: 1000,
  maxOrdersPerWindow: 1_000_000,
  rateWindow: 1,
  maxLoss: 1e12,
};

export const YOUR_LIMITS: Limits = {
  maxOrderQuantity: 5000,
  maxOrderNotional: 100_000_000,
  maxLong: 20_000,
  maxShort: 20_000,
  priceBandTicks: 300,
  maxOrdersPerWindow: 50,
  rateWindow: 1_000_000_000,
  maxLoss: 100_000_000,
};

export interface TapeEntry {
  seq: number;
  side: Side; // the aggressor's side
  price: number;
  quantity: number;
  resting: number; // the resting order's id
  restingAccount: number;
  aggressorAccount: number;
}

export function tapeEntry(t: Trade): TapeEntry {
  const buyAggressed = t.aggressor === t.buyOrder;
  return {
    seq: t.seq,
    side: buyAggressed ? "buy" : "sell",
    price: t.price,
    quantity: t.quantity,
    resting: buyAggressed ? t.sellOrder : t.buyOrder,
    restingAccount: buyAggressed ? t.sellAccount : t.buyAccount,
    aggressorAccount: buyAggressed ? t.buyAccount : t.sellAccount,
  };
}

/**
 * Simulated time a visitor's action takes. The generator moves the clock while the book plays; when it is paused
 * (or never plays, under reduced motion) the visitor's own actions still have to move it, or their orders would
 * all fall in one rate window and be refused. 100 ms an action keeps them well inside YOUR_LIMITS' 50 a second.
 */
const VISITOR_STEP = 100_000_000;

export class LiveMarket {
  readonly engine: Engine;
  private gen: Generator;
  private now = 0;
  private nextId = 1_000_000_000;
  private listeners = new Set<() => void>();
  version = 0;
  messages = 0;
  tradeCount = 0;
  yourRejects = 0;
  tape: TapeEntry[] = [];
  /** prices traded since the chart last took them */
  flashes: { side: Side; price: number }[] = [];

  constructor(F: FulcrumModule) {
    this.engine = new F.Engine();
    must(this.engine.init({ referenceSeed: MID, maxAbsPrice: 1_000_000, symbol: "FULCRUM" }));
    for (const a of [1, 2, 3]) must(this.engine.registerAccount(a, WIDE));
    must(this.engine.registerAccount(YOU, YOUR_LIMITS));
    this.gen = new F.Generator();
    must(
      this.gen.init({ mid: MID, band: 20, minQuantity: 1, maxQuantity: 400, meanInterarrival: 0.001, cancelProbability: 0.3, seed: SEED, accounts: 3 }),
    );
  }

  subscribe = (fn: () => void) => {
    this.listeners.add(fn);
    return () => void this.listeners.delete(fn);
  };
  getVersion = () => this.version;
  private changed() {
    this.version++;
    for (const fn of this.listeners) fn();
  }

  private record(r: VenueResult) {
    for (const t of r.trades) {
      const e = tapeEntry(t);
      this.tape.unshift(e);
      this.flashes.push({ side: e.side === "buy" ? "sell" : "buy", price: e.price });
    }
    if (this.tape.length > 60) this.tape.length = 60;
    this.tradeCount += r.trades.length;
  }

  /** Apply `count` generator events. */
  step(count: number, quiet = false) {
    for (let i = 0; i < count; i++) {
      const ev = must(this.gen.next());
      this.now = Math.max(this.now, ev.time);
      const r =
        ev.type === "add"
          ? this.engine.submit({ id: ev.id, account: ev.account, side: ev.side, type: "limit", price: ev.price, quantity: ev.quantity }, this.now)
          : this.engine.cancel(ev.id, ev.account, this.now);
      this.messages++;
      if (r.ok && !quiet) this.record(r);
      else if (r.ok) this.tradeCount += r.trades.length;
    }
    if (quiet) this.flashes = [];
    this.changed();
  }

  /** The visitor's order, as account YOU. Returns the venue's answer and the id it was sent with. */
  send(order: Omit<NewOrder, "id" | "account">): { id: number; result: Ok<VenueResult> } {
    const id = this.nextId++;
    this.now += VISITOR_STEP;
    const r = this.engine.submit({ ...order, id, account: YOU }, this.now);
    this.messages++;
    if (r.ok) {
      this.record(r);
      if (r.status === "Rejected") this.yourRejects++;
    }
    this.changed();
    return { id, result: r };
  }

  cancel(id: number) {
    this.now += VISITOR_STEP;
    const r = this.engine.cancel(id, YOU, this.now);
    this.messages++;
    this.changed();
    return r;
  }

  reduce(id: number, quantity: number) {
    this.now += VISITOR_STEP;
    const r = this.engine.reduce(id, YOU, quantity, this.now);
    this.messages++;
    this.changed();
    return r;
  }

  replace(id: number, price: number, quantity: number) {
    this.now += VISITOR_STEP;
    const r = this.engine.replace(id, YOU, price, quantity, this.now);
    this.messages++;
    if (r.ok) {
      this.record(r);
      if (r.status === "Rejected") this.yourRejects++;
    }
    this.changed();
    return r;
  }

  takeFlashes() {
    const f = this.flashes;
    this.flashes = [];
    return f;
  }
}

export interface LevelView {
  price: number;
  orders: { id: number; account: string; quantity: number; mine: boolean; seq: number }[];
}

/** `levels` ticks each side from the best prices, empty ticks included, each with its queue front first. */
export function depthOf(engine: Engine, levels: number): { bids: LevelView[]; asks: LevelView[] } {
  const s = must(engine.state(1));
  const side = (which: Side, best: number | null) => {
    if (best === null) return [];
    const out: LevelView[] = [];
    for (let k = 0; k < levels; k++) {
      const price = which === "buy" ? best - k : best + k;
      const q = engine.queue(which, price);
      out.push({
        price,
        orders: q.ok
          ? q.orders.map((o) => ({ id: o.id, account: ACCOUNT_NAMES[o.account] ?? `#${o.account}`, quantity: o.quantity, mine: o.account === YOU, seq: o.seq }))
          : [],
      });
    }
    return out;
  };
  return { bids: side("buy", s.bestBid), asks: side("sell", s.bestAsk) };
}
