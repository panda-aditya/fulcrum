import { describe, expect, it } from "vitest";
import { DEPTH_LEVELS, DEPTH_ROWS, depthColumn, depthShape, latencyHeight, latencyShape, orderHeight } from "./shapes";

const level = (price: number, quantities: number[], mine = -1) => ({
  price,
  orders: quantities.map((quantity, k) => ({ id: price * 10 + k, account: "MM", quantity, mine: k === mine })),
});

describe("depthShape", () => {
  const bids = [level(9999, [100, 200], 1), level(9998, [50])];
  const asks = [level(10001, [300]), level(10002, [])];
  const s = depthShape({ bids, asks, flashes: [{ side: "sell", price: 10001 }] });
  const at = (i: number, k: number) => (DEPTH_ROWS - 1 - k) * s.cols + i;

  it("puts bids left of the gap, best next to it, and asks right", () => {
    expect(s.cols).toBe(DEPTH_LEVELS * 2 + 1);
    expect(depthColumn(DEPTH_LEVELS - 1)).toEqual({ side: "buy", k: 0 });
    expect(depthColumn(DEPTH_LEVELS)).toBeNull();
    expect(depthColumn(DEPTH_LEVELS + 1)).toEqual({ side: "sell", k: 0 });
  });

  it("draws one pin per order, front of the queue nearest", () => {
    expect(s.height[at(DEPTH_LEVELS - 1, 0)]).toBeCloseTo(orderHeight(100));
    expect(s.height[at(DEPTH_LEVELS - 1, 1)]).toBeCloseTo(orderHeight(200));
    expect(s.height[at(DEPTH_LEVELS - 1, 2)]).toBe(0);
    expect(s.height[at(DEPTH_LEVELS - 2, 0)]).toBeCloseTo(orderHeight(50));
    expect(s.height[at(DEPTH_LEVELS + 2, 0)]).toBe(0);
  });

  it("marks the visitor's orders and a level that just traded", () => {
    expect(s.mask![at(DEPTH_LEVELS - 1, 1)]).toBe(1);
    expect(s.mask![at(DEPTH_LEVELS - 1, 0)]).toBe(0);
    expect(s.mask![at(DEPTH_LEVELS + 1, 0)]).toBeGreaterThan(0);
  });

  it("reads the pin under the cursor", () => {
    expect(s.read!(DEPTH_LEVELS - 1, DEPTH_ROWS - 2)).toBe("Bid 99.99 · order 2 of 2 · 200 shares · MM");
    expect(s.read!(DEPTH_LEVELS, 0)).toBe("The spread");
    expect(s.read!(DEPTH_LEVELS + 2, 0)).toBe("Ask 100.02 · empty");
  });

  it("copes with an empty book", () => {
    const e = depthShape({ bids: [], asks: [], flashes: [] });
    expect(e.height.every((h) => h === 0)).toBe(true);
  });
});

describe("latencyShape", () => {
  const rows = [
    { workload: "a", ns: [50, 100, 200, 400] },
    { workload: "b", ns: [60, 120, 240, 4000] },
  ];
  const s = latencyShape(rows, ["P50", "P90", "P99", "P99.9"]);
  it("gives each workload and percentile a block, on a log scale", () => {
    expect(s.cols).toBe(5);
    expect(s.rows).toBe(11);
    expect(s.height[0]).toBeCloseTo(latencyHeight(50));
    expect(s.height[3 * s.cols + 3]).toBeCloseTo(latencyHeight(120));
    expect(s.height[2]).toBe(0); // the gap between blocks
    expect(latencyHeight(160) - latencyHeight(80)).toBeCloseTo(latencyHeight(320) - latencyHeight(160));
  });
  it("reads values", () => {
    expect(s.read!(4, 10)).toContain("b · P99.9");
    expect(s.read!(2, 0)).toBeNull();
  });
});
