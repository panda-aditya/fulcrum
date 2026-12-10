/**
 * lib/fulcrum.ts
 *
 * Loads Fulcrum's core, compiled to WebAssembly (site/wasm), and describes what it exposes. The module is
 * served from public/wasm and loaded with an import the bundler leaves alone, so its own loader finds the
 * .wasm next to it under the site's base path. Every call returns { ok }; a refused input comes back as
 * { ok: false, message } rather than an exception.
 */

export const BASE = process.env.NEXT_PUBLIC_BASE_PATH ?? "";

export type Side = "buy" | "sell";

export interface Failure {
  ok: false;
  message: string;
}
export type Ok<T> = (T & { ok: true }) | Failure;

export interface Trade {
  seq: number;
  buyOrder: number;
  sellOrder: number;
  buyAccount: number;
  sellAccount: number;
  aggressor: number;
  price: number;
  quantity: number;
}

export interface VenueResult {
  status: "Accepted" | "Rejected" | "FokUnfilled" | "NotOwner" | "UnknownOrder" | "Halted";
  reason: string | null;
  trades: Trade[];
  resting: number;
  selfTradeCancelled: { id: number; quantity: number }[];
  aggressorCancelled: number;
  killedAccounts: number[];
  killCancelled: number[];
}

export interface BookState {
  bestBid: number | null;
  bestAsk: number | null;
  lastTrade: number | null;
  reference: number;
  halted: boolean;
  globalKill: boolean;
  orders: number;
  bids: [number, number][];
  asks: [number, number][];
}

export interface QueueOrder {
  id: number;
  account: number;
  quantity: number;
  seq: number;
}

export interface AccountState {
  position: number;
  realized: number;
  unrealized: number;
  total: number;
  openBuy: number;
  openSell: number;
  killed: boolean;
  registered: boolean;
}

export interface Limits {
  maxOrderQuantity: number;
  maxOrderNotional: number;
  maxLong: number;
  maxShort: number;
  priceBandTicks: number;
  maxOrdersPerWindow: number;
  rateWindow: number;
  maxLoss: number;
}

export interface NewOrder {
  id: number;
  account: number;
  side: Side;
  type: "limit" | "market";
  price?: number;
  quantity: number;
  tif?: "GTC" | "IOC" | "FOK";
}

export interface Engine {
  init(config: { referenceSeed: number; maxAbsPrice: number; selfTradePolicy?: "CancelResting" | "CancelAggressor"; symbol?: string }): Ok<object>;
  registerAccount(account: number, limits: Limits): Ok<object>;
  submit(order: NewOrder, now: number): Ok<VenueResult>;
  cancel(id: number, account: number, now: number): Ok<VenueResult>;
  reduce(id: number, account: number, quantity: number, now: number): Ok<VenueResult>;
  replace(id: number, account: number, price: number, quantity: number, now: number): Ok<VenueResult>;
  kill(account: number, engage: boolean): Ok<{ cancelled: number[] }>;
  killAll(engage: boolean): Ok<{ cancelled: number[] }>;
  state(levels: number): Ok<BookState>;
  queue(side: Side, price: number): Ok<{ orders: QueueOrder[] }>;
  order(id: number): Ok<{ resting: boolean; account?: number; side?: Side; price?: number; quantity?: number; seq?: number }>;
  account(account: number, mark?: number | null): Ok<AccountState>;
  delete(): void;
}

export interface GeneratorEvent {
  type: "add" | "cancel";
  id: number;
  side: Side;
  price: number;
  quantity: number;
  account: number;
  time: number;
}

export interface Generator {
  init(config: {
    mid: number;
    band: number;
    minQuantity: number;
    maxQuantity: number;
    meanInterarrival: number;
    cancelProbability: number;
    seed: number;
    accounts: number;
  }): Ok<object>;
  next(): Ok<GeneratorEvent>;
  delete(): void;
}

export interface ReplayStats {
  messages: number;
  byType: number[];
  rowsScored: number;
  rowsAgreed: number;
  rowsTopAgreed: number;
  executionsAgreed: number;
  executionsWrong: number;
  executionsUnverifiable: number;
  executionsAfterResync: number;
  venueRejects: number;
  inconsistent: number;
  levelsResynced: number;
  resyncAdded: number;
  resyncTrimmed: number;
  resyncSwapped: number;
  resyncRestored: number;
  rowsRepaired: number;
  firstDivergentLine: number | null;
  fullyAgreed: boolean;
}

export interface ReplayProgress {
  done: boolean;
  line: number;
  stats: ReplayStats;
  hash?: bigint;
  hashHex?: string;
  levels?: number;
}

export interface ReplayRun {
  init(messages: string, orderbook: string, config: { repair?: boolean; complete?: boolean }): Ok<ReplayProgress>;
  step(count: number): Ok<ReplayProgress>;
  delete(): void;
}

export interface FulcrumModule {
  Engine: new () => Engine;
  Generator: new () => Generator;
  ReplayRun: new () => ReplayRun;
  replay(messages: string, orderbook: string, config: { repair?: boolean; complete?: boolean }): Ok<ReplayProgress>;
}

let loading: Promise<FulcrumModule> | null = null;

/** The core, loaded once per page. */
export function loadFulcrum(): Promise<FulcrumModule> {
  if (!loading) {
    const url = `${BASE}/wasm/fulcrum.mjs`;
    loading = import(/* webpackIgnore: true */ /* turbopackIgnore: true */ url)
      .then((m: { default: (o: object) => Promise<FulcrumModule> }) =>
        m.default({ locateFile: (file: string) => `${BASE}/wasm/${file}` }),
      )
      .catch((error) => {
        loading = null;
        throw error;
      });
  }
  return loading;
}

/** Unwraps a result, throwing its message: for calls whose inputs the page itself built. */
export function must<T>(r: Ok<T>): T {
  if (!r.ok) throw new Error(r.message);
  return r;
}
