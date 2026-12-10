import { describe, expect, it } from "vitest";
import { money, n, ns, px, signed } from "./format";

describe("format", () => {
  it("shows ticks as dollars and cents without floating point", () => {
    expect(px(10000)).toBe("100.00");
    expect(px(9999)).toBe("99.99");
    expect(px(5)).toBe("0.05");
    expect(px(-1205)).toBe("-12.05");
  });
  it("formats counts, signs, money and nanoseconds", () => {
    expect(n(1234567)).toBe("1,234,567");
    expect(signed(5)).toBe("+5");
    expect(signed(0)).toBe("0");
    expect(money(-181000)).toBe("−$1810.00");
    expect(ns(1500)).toMatch(/1\.5\s?µs/);
  });
});
