import { describe, expect, it } from "vitest";
import { money, n, ns, parseCents, parseShares, px, signed } from "./format";

describe("format", () => {
  it("shows ticks as dollars and cents without floating point", () => {
    expect(px(10000)).toBe("100.00");
    expect(px(9999)).toBe("99.99");
    expect(px(5)).toBe("0.05");
    expect(px(-1205)).toBe("-12.05");
  });
  it("parses prices as whole cents and refuses anything finer", () => {
    expect(parseCents("100.05")).toBe(10005);
    expect(parseCents("100.5")).toBe(10050);
    expect(parseCents("99")).toBe(9900);
    expect(parseCents(" 0.07 ")).toBe(7);
    expect(parseCents("100.004")).toBeNull();
    expect(parseCents("1e2")).toBeNull();
    expect(parseCents("-1")).toBeNull();
    expect(parseCents("")).toBeNull();
    expect(parseShares("300")).toBe(300);
    expect(parseShares("0")).toBeNull();
    expect(parseShares("1.5")).toBeNull();
    expect(parseShares("12345678901")).toBeNull();
  });
  it("formats counts, signs, money and nanoseconds", () => {
    expect(n(1234567)).toBe("1,234,567");
    expect(signed(5)).toBe("+5");
    expect(signed(0)).toBe("0");
    expect(money(-181000)).toBe("−$1810.00");
    expect(ns(1500)).toMatch(/1\.5\s?µs/);
  });
});
