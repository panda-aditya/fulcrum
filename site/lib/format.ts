/**
 * lib/format.ts
 *
 * Display helpers. The engine works in integer ticks and whole shares; conversion to dollars happens only here,
 * at the edge, as the engine's own rule says.
 */

/** The live book's tick: one cent. */
export const TICK_DOLLARS = 0.01;

/** 10000 ticks -> "100.00" */
export function px(ticks: number | null | undefined): string {
  if (ticks === null || ticks === undefined) return "—";
  const sign = ticks < 0 ? "-" : "";
  const a = Math.abs(ticks);
  return `${sign}${Math.floor(a / 100)}.${String(a % 100).padStart(2, "0")}`;
}

/**
 * "100.05" -> 10005 ticks, built from the digits so no floating point is involved; null for anything that isn't
 * dollars and at most two decimal places (sub-cent prices are refused, not rounded).
 */
export function parseCents(text: string): number | null {
  const m = /^\s*(\d{1,7})(?:\.(\d{1,2}))?\s*$/.exec(text);
  if (!m) return null;
  return Number(m[1]) * 100 + Number((m[2] ?? "").padEnd(2, "0"));
}

/** "300" -> 300; null for anything but a positive whole number of shares up to a billion */
export function parseShares(text: string): number | null {
  const m = /^\s*(\d{1,10})\s*$/.exec(text);
  if (!m) return null;
  const q = Number(m[1]);
  return q > 0 && q <= 1_000_000_000 ? q : null;
}

export const n = (x: number) => x.toLocaleString("en-US");

export const signed = (x: number) => (x > 0 ? `+${n(x)}` : n(x));

/** P&L in tick·share units as dollars: 12345 -> "$123.45" */
export function money(tickShares: number): string {
  const sign = tickShares < 0 ? "−" : tickShares > 0 ? "+" : "";
  return `${sign}$${px(Math.abs(tickShares))}`;
}

/** 1500 -> "1.5 µs", 281 -> "281 ns" */
export const ns = (x: number) => (x < 1000 ? `${x} ns` : `${(x / 1000).toFixed(1)} µs`);

/** Why a pre-trade check refused an order, in words. */
export const REASONS: Record<string, string> = {
  PriceOutOfRange: "The price is outside the venue's allowed range.",
  UnknownAccount: "The account isn't registered; the venue fails closed.",
  KillSwitch: "The account's kill switch is on: new orders are refused, cancels still work.",
  RateLimited: "Too many orders inside the rate window.",
  OrderQuantity: "Above the maximum order size.",
  NoReferencePrice: "There is no reference price to measure the band against.",
  PriceBand: "Too far from the reference price.",
  OrderNotional: "Price × quantity is above the maximum order notional.",
  PositionLimit: "The worst case, counting open orders, would pass the position limit.",
};
