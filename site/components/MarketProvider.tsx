/**
 * components/MarketProvider.tsx
 *
 * Loads the engine after the page has painted, builds the live market (lib/market.ts) and runs it: the
 * generator sends a few orders every frame while the book is playing. It never plays on its own when the
 * device asks for reduced motion, and it pauses while the tab is hidden or neither the book nor the matching
 * section is on screen.
 */

"use client";

import { createContext, useCallback, useContext, useEffect, useRef, useState, useSyncExternalStore } from "react";
import { type FulcrumModule, loadFulcrum } from "@/lib/fulcrum";
import { LiveMarket } from "@/lib/market";
import { useReducedMotion } from "@/lib/pins/support";

interface MarketContext {
  F: FulcrumModule | null;
  market: LiveMarket | null;
  error: string | null;
  playing: boolean;
  setPlaying: (on: boolean) => void;
  speed: number;
  setSpeed: (s: number) => void;
  /** one generator message, for the Step button */
  step: () => void;
}

const Ctx = createContext<MarketContext | null>(null);

export function useMarket(): MarketContext {
  const c = useContext(Ctx);
  if (!c) throw new Error("useMarket outside MarketProvider");
  return c;
}

const noop = () => () => {};
/** Re-renders whenever the live market changes. */
export function useMarketVersion(market: LiveMarket | null): number {
  return useSyncExternalStore(market?.subscribe ?? noop, market?.getVersion ?? (() => 0), () => 0);
}

const PER_SECOND = 6; // generator messages a second at 1x

export default function MarketProvider({ children }: { children: React.ReactNode }) {
  const [F, setF] = useState<FulcrumModule | null>(null);
  const [market, setMarket] = useState<LiveMarket | null>(null);
  const [error, setError] = useState<string | null>(null);
  const reduce = useReducedMotion();
  const [choice, setChoice] = useState<boolean | null>(null);
  const playing = choice ?? !reduce;
  const [speed, setSpeed] = useState(1);
  const acc = useRef(0);
  const [onScreen, setOnScreen] = useState(true);

  useEffect(() => {
    let dead = false;
    loadFulcrum()
      .then((mod) => {
        if (dead) return;
        const m = new LiveMarket(mod);
        m.step(3000, true); // a book to start from
        setF(mod);
        setMarket(m);
      })
      .catch((e: unknown) => !dead && setError(e instanceof Error ? e.message : String(e)));
    return () => {
      dead = true;
    };
  }, []);

  useEffect(() => {
    if (!market || typeof IntersectionObserver === "undefined") return;
    const els = ["book", "matching"].map((id) => document.getElementById(id)).filter((e): e is HTMLElement => !!e);
    if (!els.length) return;
    const seen = new Map<Element, boolean>();
    const io = new IntersectionObserver((entries) => {
      for (const e of entries) seen.set(e.target, e.isIntersecting);
      setOnScreen([...seen.values()].some(Boolean));
    });
    els.forEach((e) => io.observe(e));
    return () => io.disconnect();
  }, [market]);

  useEffect(() => {
    if (!market || !playing || !onScreen) return;
    let raf = 0,
      last = 0;
    const frame = (t: number) => {
      raf = requestAnimationFrame(frame);
      if (document.hidden) {
        last = 0;
        return;
      }
      const dt = last ? Math.min(0.25, (t - last) / 1000) : 0;
      last = t;
      acc.current += dt * PER_SECOND * speed;
      const k = Math.floor(acc.current);
      if (k > 0) {
        acc.current -= k;
        market.step(k);
      }
    };
    raf = requestAnimationFrame(frame);
    return () => cancelAnimationFrame(raf);
  }, [market, playing, speed, onScreen]);

  const setPlaying = useCallback((on: boolean) => setChoice(on), []);
  const step = useCallback(() => market?.step(1), [market]);

  return <Ctx.Provider value={{ F, market, error, playing, setPlaying, speed, setSpeed, step }}>{children}</Ctx.Provider>;
}
