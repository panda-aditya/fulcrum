/**
 * components/PinChart.tsx
 *
 * A chart drawn as a 3D field of pins (lib/pins/engine.ts), in the style of adityapanda.dev. The flat version
 * (`fallback`) is what the page first renders and what stays on devices without WebGL, or when the graphics
 * context is lost; the 3D field fades in over it once three.js has loaded. The canvas is hidden from screen
 * readers: each chart carries its numbers in text or a table beside it.
 *
 * Hover reads the value under the cursor into the readout at the bottom left; drag turns the view; double
 * click turns it back; a click sends a ripple (and, where the chart asks, picks the pin under it).
 *
 * Taken from Lumina's report, the same author's.
 */

"use client";

import { ReactNode, useEffect, useRef, useState } from "react";
import type { PinField } from "@/lib/pins/engine";
import type { PinShape } from "@/lib/pins/shapes";
import { useFinePointer, useReducedMotion, useWebGL } from "@/lib/pins/support";

interface PinChartProps {
  shape: PinShape | null;
  /** the readout's title, e.g. "Value distribution" */
  name: string;
  /** CSS height of the 3D view */
  height: string;
  fallback: ReactNode;
  bloom?: boolean;
  dim?: boolean;
  onPick?: (i: number, j: number) => void;
}

const HINT_FINE = "Hover to read · drag to turn";
const HINT_TOUCH = "Tap to read · drag sideways to turn";

export default function PinChart({ shape, name, height, fallback, bloom = false, dim = false, onPick }: PinChartProps) {
  const pickRef = useRef(onPick);
  useEffect(() => {
    pickRef.current = onPick;
  }, [onPick]);
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const labelsRef = useRef<HTMLDivElement>(null);
  const fieldRef = useRef<PinField | null>(null);
  const shapeRef = useRef(shape);
  const webgl = useWebGL();
  const [failed, setFailed] = useState(false);
  const mode = webgl && !failed ? "3d" : "flat";
  const [ready, setReady] = useState(false);
  const [read, setRead] = useState<string | null>(null);
  const hint = useFinePointer() ? HINT_FINE : HINT_TOUCH;
  const reduce = useReducedMotion();

  useEffect(() => {
    shapeRef.current = shape;
    if (shape) fieldRef.current?.set(shape);
  }, [shape]);

  useEffect(() => {
    if (mode !== "3d") return;
    let dead = false;
    import("@/lib/pins/engine")
      .then((m) => {
        const canvas = canvasRef.current,
          labels = labelsRef.current,
          first = shapeRef.current;
        if (dead || !canvas || !labels || !first) return;
        try {
          fieldRef.current = m.startPins(first, {
            canvas,
            labels,
            onRead: setRead,
            onPick: (i, j) => pickRef.current?.(i, j),
            onFail: () => {
              fieldRef.current?.stop();
              fieldRef.current = null;
              setReady(false);
              setFailed(true);
            },
            reduceMotion: reduce,
            bloom,
          });
          setReady(true);
        } catch {
          setFailed(true);
        }
      })
      .catch(() => setFailed(true));
    return () => {
      dead = true;
      fieldRef.current?.stop();
      fieldRef.current = null;
      setReady(false);
    };
    // the field is started once per mode; later shapes go through set() in the effect above
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [mode, reduce, bloom, shape === null]);

  return (
    <div className="pin-chart">
      <div className="relative" style={ready ? { height } : undefined}>
        {!ready && fallback}
        {mode === "3d" && shape && (
          <div
            className={`absolute inset-0 transition-opacity duration-700 ${ready ? (dim ? "opacity-70" : "opacity-100") : "pointer-events-none opacity-0"}`}
            aria-hidden="true"
          >
            <canvas ref={canvasRef} className="pin-canvas block h-full w-full" />
            <div ref={labelsRef} className="pin-labels" />
          </div>
        )}
      </div>
      {ready && (
        <div className="pin-hud" aria-hidden="true">
          <b>{name}</b>
          <span>{read ?? hint}</span>
        </div>
      )}
    </div>
  );
}
