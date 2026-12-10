/**
 * lib/pins/shapes.ts
 *
 * The report's charts as grids of pins: pure functions from the engine's numbers to pin heights, colours, the
 * pins in the accent, labels, and what the cursor reads at each pin. lib/pins/engine.ts draws them. Kept free of
 * three.js and the DOM, so they are cheap to test (shapes.test.ts) and to rebuild on every update.
 */

import { ns, n, px } from "@/lib/format";

export interface PinView {
  /** turn around the vertical axis, radians; 0 looks straight down the rows */
  azimuth: number;
  /** angle above the floor, radians */
  elevation: number;
  /** how far a drag may turn the view either side, radians */
  turn?: number;
  fov?: number;
  /** >1 stands further back */
  fit?: number;
  /** the tallest pin the view should allow for, world units */
  height?: number;
  /** where the camera looks, as a share of `height` */
  lookY?: number;
  panX?: number;
  panZ?: number;
}

export interface PinLabel {
  text: string;
  /** column and row the label sits on (fractions allowed) */
  i: number;
  j: number;
  /** height in world units; default: just above that pin */
  y?: number;
  accent?: boolean;
  minor?: boolean;
}

export interface PinShape {
  cols: number;
  rows: number;
  /** per pin, row by row: height in world units (a pin is one unit apart from the next) */
  height: Float32Array;
  /** per pin, sRGB 0..1; -1 leaves the pin in the field's own greys */
  color?: Float32Array;
  /** per pin, 0..1: how much of the accent it takes */
  mask?: Float32Array;
  /** pins coloured all the way down (blocks of colour) rather than rising from dark metal to a coloured top */
  solid?: boolean;
  /** a level plane */
  plane?: { y: number; cols?: number; rows?: number } | null;
  labels?: PinLabel[];
  read?: (i: number, j: number) => string | null;
  view: PinView;
  /** radius of the cursor's light, in pins */
  light?: number;
  /** move to the new heights at once (a live chart), rather than sweeping across */
  quick?: boolean;
}

/* ---------- 01: the depth of the live book ---------- */

export interface DepthOrder {
  id: number;
  account: string;
  quantity: number;
  mine: boolean;
}

export interface DepthLevel {
  price: number;
  /** front of the queue first */
  orders: DepthOrder[];
}

export interface DepthInput {
  /** best first, one entry per tick, empty levels included */
  bids: DepthLevel[];
  asks: DepthLevel[];
  /** prices traded since the last update, by the resting side */
  flashes: { side: "buy" | "sell"; price: number }[];
}

export const DEPTH_LEVELS = 12;
export const DEPTH_ROWS = 6;
const ASK_COLOUR = [0.49, 0.58, 0.66];

/** Where a column of the depth field sits: bids left of the gap (best bid next to it), asks right. */
export function depthColumn(i: number): { side: "buy" | "sell"; k: number } | null {
  if (i < DEPTH_LEVELS) return { side: "buy", k: DEPTH_LEVELS - 1 - i };
  if (i === DEPTH_LEVELS) return null;
  return { side: "sell", k: i - DEPTH_LEVELS - 1 };
}

export const orderHeight = (quantity: number) => 0.3 + 3.2 * Math.min(1, quantity / 400);

/**
 * Each pin is one resting order: columns are price levels a tick apart (bids on the left, asks on the right, the
 * spread between), rows run from the front of each level's queue to the back. The visitor's orders are in the
 * accent; a level that just traded flashes at the front.
 */
export function depthShape(d: DepthInput): PinShape {
  const cols = DEPTH_LEVELS * 2 + 1,
    rows = DEPTH_ROWS;
  const height = new Float32Array(cols * rows);
  const color = new Float32Array(cols * rows * 3).fill(-1);
  const mask = new Float32Array(cols * rows);
  const level = (i: number) => {
    const c = depthColumn(i);
    if (!c) return null;
    return { ...c, level: (c.side === "buy" ? d.bids : d.asks)[c.k] };
  };
  for (let i = 0; i < cols; i++) {
    const l = level(i);
    if (!l?.level) continue;
    const flashed = d.flashes.some((f) => f.side === l.side && f.price === l.level.price);
    for (let k = 0; k < rows; k++) {
      // the front of each queue is the row nearest the viewer
      const id = (rows - 1 - k) * cols + i;
      const o = l.level.orders[k];
      if (l.side === "sell") color.set(ASK_COLOUR, id * 3);
      if (!o) continue;
      height[id] = orderHeight(o.quantity);
      if (o.mine) mask[id] = 1;
      else if (flashed && k === 0) mask[id] = 0.7;
    }
  }
  const bestBid = d.bids[0]?.price,
    bestAsk = d.asks[0]?.price;
  const labels: PinLabel[] = [];
  if (bestBid !== undefined) labels.push({ text: `Bid ${px(bestBid)}`, i: DEPTH_LEVELS - 1, j: rows + 0.4, y: 0.05 });
  if (bestAsk !== undefined) labels.push({ text: `Ask ${px(bestAsk)}`, i: DEPTH_LEVELS + 1, j: rows + 0.4, y: 0.05 });
  labels.push({ text: "back of the queues", i: 2, j: -1, y: 0.05, minor: true });
  return {
    cols,
    rows,
    height,
    color,
    mask,
    labels,
    quick: true,
    light: 1.6,
    view: { azimuth: -0.32, elevation: 0.56, turn: 1.1, height: 3.5, lookY: 0.2, fit: 0.92 },
    read: (i, j) => {
      const l = level(i);
      if (!l) return "The spread";
      if (!l.level) return null;
      const name = `${l.side === "buy" ? "Bid" : "Ask"} ${px(l.level.price)}`;
      const total = l.level.orders.reduce((a, o) => a + o.quantity, 0);
      const k = rows - 1 - j;
      const o = l.level.orders[k];
      if (!l.level.orders.length) return `${name} · empty`;
      if (!o) return `${name} · ${l.level.orders.length} orders, ${n(total)} shares`;
      return `${name} · order ${k + 1} of ${l.level.orders.length} · ${n(o.quantity)} shares · ${o.account}`;
    },
  };
}

/* ---------- 05: latency by workload and percentile ---------- */

export interface LatencyRow {
  workload: string;
  ns: number[];
}

const BLOCK = 2;

/** Each workload is a block of pins per percentile, P50 at the front to P99.9 at the back; height is log scale. */
export function latencyShape(rowsIn: LatencyRow[], percentiles: string[]): PinShape {
  const W = rowsIn.length,
    P = percentiles.length;
  const cols = W * (BLOCK + 1) - 1,
    rows = P * (BLOCK + 1) - 1;
  const height = new Float32Array(cols * rows);
  const mask = new Float32Array(cols * rows);
  const cell = (i: number, j: number) =>
    i % (BLOCK + 1) === BLOCK || j % (BLOCK + 1) === BLOCK ? null : { w: Math.floor(i / (BLOCK + 1)), p: Math.floor(j / (BLOCK + 1)) };
  for (let j = 0; j < rows; j++)
    for (let i = 0; i < cols; i++) {
      const c = cell(i, j);
      if (!c) continue;
      height[j * cols + i] = latencyHeight(rowsIn[c.w].ns[c.p]);
      if (c.p === P - 1) mask[j * cols + i] = 0.35;
    }
  const labels: PinLabel[] = rowsIn.map((r, w) => ({ text: r.workload, i: w * (BLOCK + 1) + (BLOCK - 1) / 2, j: -1.2, y: 0.05, minor: true }));
  percentiles.forEach((p, k) => labels.push({ text: p, i: -1.4, j: k * (BLOCK + 1) + (BLOCK - 1) / 2, y: 0.05, minor: true }));
  return {
    cols,
    rows,
    height,
    mask,
    labels,
    light: 1.4,
    view: { azimuth: -0.55, elevation: 0.55, turn: 0.9, height: 4.4, lookY: 0.3, fit: 1.15 },
    read: (i, j) => {
      const c = cell(i, j);
      if (!c) return null;
      return `${rowsIn[c.w].workload} · ${percentiles[c.p]} · ${ns(rowsIn[c.w].ns[c.p])}`;
    },
  };
}

/** log scale: 40 ns is the floor, each doubling adds the same height */
export const latencyHeight = (x: number) => Math.max(0.15, Math.log2(x / 40) * 0.62);
