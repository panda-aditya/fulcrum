/**
 * lib/pins/support.ts
 *
 * What the 3D charts need to know about the browser before loading three.js: whether WebGL works, whether the
 * screen is narrow, whether the device asks for reduced motion, and whether it has a fine pointer.
 */

"use client";

import { useSyncExternalStore } from "react";

let webgl: boolean | null = null;

/** Whether this browser can draw WebGL (checked once, on a throwaway canvas). */
export function canRunPins(): boolean {
  if (webgl !== null) return webgl;
  try {
    const c = document.createElement("canvas");
    const gl = (c.getContext("webgl2") || c.getContext("webgl")) as WebGLRenderingContext | null;
    gl?.getExtension("WEBGL_lose_context")?.loseContext();
    webgl = !!gl;
  } catch {
    webgl = false;
  }
  return webgl;
}

const never = () => () => {};
/** False while rendering on the server and in the first paint; then whether WebGL works. */
export const useWebGL = () => useSyncExternalStore(never, canRunPins, () => false);

function useMedia(query: string): boolean {
  return useSyncExternalStore(
    (onChange) => {
      const mq = window.matchMedia(query);
      mq.addEventListener("change", onChange);
      return () => mq.removeEventListener("change", onChange);
    },
    () => window.matchMedia(query).matches,
    () => false,
  );
}

/** Phones and portrait tablets: the charts use fewer, larger pins. */
export const useNarrow = () => useMedia("(max-width: 759px)");
export const useReducedMotion = () => useMedia("(prefers-reduced-motion: reduce)");
export const useFinePointer = () => useMedia("(pointer: fine)");
