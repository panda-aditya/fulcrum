/**
 * lib/pins/engine.ts
 *
 * A small three.js field of physical pins, in the look of adityapanda.dev's field: dark metal pins whose tops
 * rise to a grey, one orange accent, a key light with soft shadows, and a cursor that is a light (pins under it
 * glow and lift, moving sends ripples, a click sends a shockwave). Dragging turns the view; a double click
 * turns it back.
 *
 * Each chart hands it a grid of pin heights (lib/pins/shapes.ts) and, when the data changes, a new grid: the
 * pins move to their new heights instead of the chart being redrawn. It draws only while something moves and
 * the chart is on screen, and loads only in the browser (components/PinChart.tsx imports it on demand).
 *
 * Taken from Lumina's report (the same author's), with two additions for a live chart: a shape marked `quick`
 * moves to its new heights at once instead of sweeping, and a click on a pin is reported through `onPick`.
 */

import * as THREE from "three";
import { RoomEnvironment } from "three/examples/jsm/environments/RoomEnvironment.js";
import { EffectComposer } from "three/examples/jsm/postprocessing/EffectComposer.js";
import { RenderPass } from "three/examples/jsm/postprocessing/RenderPass.js";
import { UnrealBloomPass } from "three/examples/jsm/postprocessing/UnrealBloomPass.js";
import { OutputPass } from "three/examples/jsm/postprocessing/OutputPass.js";

import type { PinLabel, PinShape, PinView } from "./shapes";

// Ember, as adityapanda.dev's field has it
const L = {
  bg: 0x0b0c0b,
  pin: 0x171a18,
  top: 0x8a9086,
  accent: 0xff4a14,
  glow: 0xff4f18,
  hot: 0xffc27a,
  rough: 0.34,
  metal: 0.62,
  env: 0.75,
  key: 3.5,
  keyCol: 0xfff0dc,
  hemi: 0.3,
  rim: 0.5,
  ao: 0.3,
  exposure: 1.05,
};

const WAVE_MAX = 1.6;

export interface PinFieldOptions {
  canvas: HTMLCanvasElement;
  /** where the labels pinned to the shape are placed (absolutely positioned children) */
  labels: HTMLElement;
  /** called with the reading under the cursor, or null when the cursor leaves */
  onRead: (text: string | null) => void;
  /** called if the field cannot carry on (graphics context lost): the chart shows its flat version */
  onFail: () => void;
  /** called with the pin clicked (not dragged), if the chart wants it */
  onPick?: (i: number, j: number) => void;
  reduceMotion: boolean;
  bloom: boolean;
}

export interface PinField {
  set(shape: PinShape): void;
  resetView(): void;
  stop(): void;
}

const clamp = (v: number, a = 0, b = 1) => Math.min(b, Math.max(a, v));
const smooth = (t: number) => t * t * (3 - 2 * t);
const hash = (x: number, y: number) => {
  const n = Math.sin(x * 127.1 + y * 311.7) * 43758.5453;
  return n - Math.floor(n);
};

export function startPins(first: PinShape, o: PinFieldOptions): PinField {
  const { canvas } = o;
  const reduce = o.reduceMotion;
  const ac = new AbortController();
  const sig = { signal: ac.signal };

  let shape = first;
  let G = { cols: shape.cols, rows: shape.rows };
  let N = G.cols * G.rows;
  const S = 1; // pin pitch, world units

  /* ---------- renderer and scene ---------- */
  const renderer = new THREE.WebGLRenderer({
    canvas,
    antialias: !o.bloom,
    alpha: false,
    powerPreference: "high-performance",
  });
  const DPR = Math.min(window.devicePixelRatio || 1, 1.75);
  renderer.setPixelRatio(DPR);
  renderer.toneMapping = THREE.ACESFilmicToneMapping;
  renderer.toneMappingExposure = L.exposure;
  renderer.shadowMap.enabled = true;
  renderer.shadowMap.type = THREE.PCFSoftShadowMap;

  const scene = new THREE.Scene();
  scene.background = new THREE.Color(L.bg);
  const pmrem = new THREE.PMREMGenerator(renderer);
  const envTex = pmrem.fromScene(new RoomEnvironment(), 0.04).texture;
  scene.environment = envTex;
  scene.fog = new THREE.Fog(L.bg, 30, 90);

  const cam = new THREE.PerspectiveCamera(30, 1, 0.5, 300);
  const keyL = new THREE.DirectionalLight(L.keyCol, L.key);
  keyL.castShadow = true;
  keyL.shadow.mapSize.set(1024, 1024);
  keyL.shadow.bias = -0.0006;
  keyL.shadow.normalBias = 0.05;
  scene.add(keyL, keyL.target);
  scene.add(new THREE.HemisphereLight(0xffffff, L.bg, L.hemi));
  const rim = new THREE.DirectionalLight(L.accent, L.rim);
  scene.add(rim);
  // a matt floor: a glossy one mirrors the rim light as a long streak above a chart that does not fill the screen
  const groundMat = new THREE.MeshStandardMaterial({
    color: new THREE.Color(L.bg).multiplyScalar(0.5),
    roughness: 1,
    metalness: 0,
    envMapIntensity: 0,
  });
  const ground = new THREE.Mesh(new THREE.PlaneGeometry(600, 600), groundMat);
  ground.rotation.x = -Math.PI / 2;
  ground.position.y = 0.005;
  ground.receiveShadow = true;
  scene.add(ground);

  // a level the data is read against (the price): a thin sheet of light glass
  const planeMat = new THREE.MeshBasicMaterial({
    color: L.accent,
    transparent: true,
    opacity: 0.1,
    depthWrite: false,
    side: THREE.DoubleSide,
  });
  const plane = new THREE.Mesh(new THREE.PlaneGeometry(1, 1), planeMat);
  plane.rotation.x = -Math.PI / 2;
  const edgeMat = new THREE.LineBasicMaterial({ color: L.accent, transparent: true, opacity: 0.75 });
  const edge = new THREE.LineLoop(new THREE.BufferGeometry(), edgeMat);
  scene.add(plane, edge);

  /* ---------- pins ---------- */
  let off = new Float32Array(0);
  let aH: THREE.InstancedBufferAttribute,
    aC: THREE.InstancedBufferAttribute,
    aM: THREE.InstancedBufferAttribute,
    aS: THREE.InstancedBufferAttribute;
  // shown heights, the heights being moved to and from, and when each pin starts and ends its move
  let shown = new Float32Array(0),
    from = new Float32Array(0),
    to = new Float32Array(0),
    delay = new Float32Array(0);
  let colFrom = new Float32Array(0),
    colTo = new Float32Array(0),
    maskFrom = new Float32Array(0),
    maskTo = new Float32Array(0);
  let heat = new Float32Array(0),
    wh = new Float32Array(0),
    wv = new Float32Array(0);
  let moveT = 0,
    moveDur = 0;

  const U = {
    uPinW: { value: S * 0.84 },
    uLift: { value: 0.55 },
    uAccent: { value: new THREE.Color(L.accent) },
    uTopCol: { value: new THREE.Color(L.top) },
    uGlowCol: { value: new THREE.Color(L.glow) },
    uHot: { value: new THREE.Color(L.hot) },
    uAo: { value: L.ao },
    uSolid: { value: 0 },
    uHmax: { value: 3.4 },
  };
  const PARS = /* glsl */ `
    attribute vec2 aOff; attribute float aH; attribute vec3 aC; attribute float aM; attribute vec2 aS;
    uniform float uPinW; uniform float uLift;
    varying float vHeat; varying float vMask; varying float vH; varying float vWy; varying vec3 vC;
  `;
  const BODY = /* glsl */ `
    float ph = max(.04, aH + aS.x * uLift + aS.y);
    vec3 transformed = vec3(position.x * uPinW + aOff.x, position.y * ph, position.z * uPinW + aOff.y);
    vHeat = aS.x; vMask = aM; vH = ph; vWy = transformed.y; vC = aC;
  `;
  const patchV = (sh: { uniforms: Record<string, unknown>; vertexShader: string }) => {
    Object.assign(sh.uniforms, U);
    sh.vertexShader = sh.vertexShader
      .replace("#include <common>", "#include <common>\n" + PARS)
      .replace("#include <begin_vertex>", BODY);
  };
  const box = new THREE.BoxGeometry(1, 1, 1);
  box.translate(0, 0.5, 0);
  const geo = new THREE.InstancedBufferGeometry();
  geo.index = box.index;
  geo.setAttribute("position", box.attributes.position);
  geo.setAttribute("normal", box.attributes.normal);

  const pinMat = new THREE.MeshStandardMaterial({
    color: L.pin,
    roughness: L.rough,
    metalness: L.metal,
    envMapIntensity: L.env,
  });
  pinMat.onBeforeCompile = (sh) => {
    patchV(sh);
    sh.fragmentShader = sh.fragmentShader
      .replace(
        "#include <common>",
        `#include <common>
        varying float vHeat; varying float vMask; varying float vH; varying float vWy; varying vec3 vC;
        uniform vec3 uAccent; uniform vec3 uTopCol; uniform vec3 uGlowCol; uniform vec3 uHot; uniform float uAo; uniform float uSolid; uniform float uHmax;`,
      )
      .replace(
        "#include <color_fragment>",
        `#include <color_fragment>
        float pao = mix(uAo, 1., smoothstep(0., 1.2, vWy));
        float pht = clamp(vHeat, 0., 1.);
        vec3 top = mix(uTopCol, vC, step(0., vC.r));
        float rise = mix(smoothstep(.3, uHmax, vH) * .95, mix(.55, 1., smoothstep(0., .6, vWy)), uSolid * step(0., vC.r));
        diffuseColor.rgb = mix(diffuseColor.rgb, top, rise);
        diffuseColor.rgb = mix(diffuseColor.rgb, uAccent, clamp(vMask + pht * .3, 0., 1.));
        diffuseColor.rgb *= pao;`,
      )
      .replace(
        "#include <metalnessmap_fragment>",
        `#include <metalnessmap_fragment>
        // blocks of colour are painted rather than metal, so their colour reads true under the lights
        float paint = uSolid * step(0., vC.r);
        metalnessFactor = mix(metalnessFactor, .08, paint);
        roughnessFactor = mix(roughnessFactor, .5, paint);`,
      )
      .replace(
        "#include <emissive_fragment>",
        `#include <emissive_fragment>
        totalEmissiveRadiance += mix(uGlowCol, uHot, smoothstep(.4, 1., pht)) * (pow(pht, 1.5) * 2.4 + vMask * 1.1) * mix(.3, 1., pao);`,
      );
  };
  const depthMat = new THREE.MeshDepthMaterial({ depthPacking: THREE.RGBADepthPacking });
  depthMat.onBeforeCompile = patchV;
  const pins = new THREE.Mesh(geo, pinMat);
  pins.customDepthMaterial = depthMat;
  pins.frustumCulled = false;
  pins.castShadow = pins.receiveShadow = true;
  scene.add(pins);

  let composer: EffectComposer | null = null;
  let bloomPass: UnrealBloomPass | null = null;
  if (o.bloom) {
    try {
      const rt = new THREE.WebGLRenderTarget(4, 4, { type: THREE.HalfFloatType, samples: 4 });
      composer = new EffectComposer(renderer, rt);
      composer.addPass(new RenderPass(scene, cam));
      bloomPass = new UnrealBloomPass(new THREE.Vector2(256, 256), 0.5, 0.6, 0.5);
      composer.addPass(bloomPass);
      composer.addPass(new OutputPass());
    } catch {
      composer = null;
    }
  }

  const linear = (src: Float32Array) => {
    const out = new Float32Array(src.length);
    const c = new THREE.Color();
    for (let i = 0; i < src.length; i += 3) {
      if (src[i] < 0) {
        out[i] = out[i + 1] = out[i + 2] = -1;
        continue;
      }
      c.setRGB(src[i], src[i + 1], src[i + 2], THREE.SRGBColorSpace);
      out[i] = c.r;
      out[i + 1] = c.g;
      out[i + 2] = c.b;
    }
    return out;
  };

  /** (Re)build the instance buffers for a grid of a new size. */
  function allocate() {
    N = G.cols * G.rows;
    off = new Float32Array(N * 2);
    for (let j = 0; j < G.rows; j++)
      for (let i = 0; i < G.cols; i++) {
        const id = j * G.cols + i;
        off[id * 2] = (i - (G.cols - 1) / 2) * S;
        off[id * 2 + 1] = (j - (G.rows - 1) / 2) * S;
      }
    shown = new Float32Array(N);
    from = new Float32Array(N);
    to = new Float32Array(N);
    delay = new Float32Array(N);
    colFrom = new Float32Array(N * 3).fill(-1);
    colTo = new Float32Array(N * 3).fill(-1);
    maskFrom = new Float32Array(N);
    maskTo = new Float32Array(N);
    heat = new Float32Array(N);
    wh = new Float32Array(N);
    wv = new Float32Array(N);
    geo.setAttribute("aOff", new THREE.InstancedBufferAttribute(off, 2));
    aH = new THREE.InstancedBufferAttribute(new Float32Array(N), 1);
    aC = new THREE.InstancedBufferAttribute(new Float32Array(N * 3).fill(-1), 3);
    aM = new THREE.InstancedBufferAttribute(new Float32Array(N), 1);
    aS = new THREE.InstancedBufferAttribute(new Float32Array(N * 2), 2);
    for (const a of [aH, aC, aM, aS]) a.setUsage(THREE.DynamicDrawUsage);
    geo.setAttribute("aH", aH);
    geo.setAttribute("aC", aC);
    geo.setAttribute("aM", aM);
    geo.setAttribute("aS", aS);
    geo.instanceCount = N;
  }

  /* ---------- view ---------- */
  let view: PinView = shape.view;
  let az = view.azimuth,
    el = view.elevation,
    azGoal = az,
    elGoal = el;
  let W = 0,
    H = 0;
  const target = new THREE.Vector3();

  function measure() {
    const w = canvas.clientWidth,
      h = canvas.clientHeight;
    if (!w || !h || (w === W && h === H)) return false;
    W = w;
    H = h;
    renderer.setSize(W, H, false);
    cam.aspect = W / H;
    cam.fov = view.fov ?? 30;
    cam.updateProjectionMatrix();
    if (composer) {
      composer.setSize(W, H);
      bloomPass?.setSize(Math.round(W * DPR * 0.5), Math.round(H * DPR * 0.5));
    }
    return true;
  }

  const v3 = new THREE.Vector3();
  const corners = Array.from({ length: 8 }, () => new THREE.Vector3());
  const camUp = new THREE.Vector3(),
    camRight = new THREE.Vector3(),
    shift = new THREE.Vector3();
  /** Where the grid's bounding box lands on screen, in normalised device coordinates. */
  function bounds() {
    let x0 = Infinity,
      x1 = -Infinity,
      y0 = Infinity,
      y1 = -Infinity;
    cam.updateMatrixWorld();
    for (const c of corners) {
      v3.copy(c).project(cam);
      x0 = Math.min(x0, v3.x);
      x1 = Math.max(x1, v3.x);
      y0 = Math.min(y0, v3.y);
      y1 = Math.max(y1, v3.y);
    }
    return { x0, x1, y0, y1 };
  }

  function place() {
    const hw = (G.cols * S) / 2,
      hd = (G.rows * S) / 2,
      hm = view.height ?? 3.5;
    let k = 0;
    for (const x of [-hw, hw]) for (const z of [-hd, hd]) for (const y of [0, hm]) corners[k++].set(x, y, z);
    target.set(view.panX ?? 0, hm * (view.lookY ?? 0.32), view.panZ ?? 0);
    // Stand back until the grid's box fills the view (to 1/fit of it), then centre it: projected corners,
    // rather than a formula, so perspective (the near corner looks bigger) is allowed for.
    let dist = Math.hypot(hw, hd, hm) * 3;
    const fill = 0.94 / (view.fit ?? 1);
    for (let it = 0; it < 6; it++) {
      cam.position.set(
        target.x + dist * Math.cos(el) * Math.sin(az),
        target.y + dist * Math.sin(el),
        target.z + dist * Math.cos(el) * Math.cos(az),
      );
      cam.lookAt(target);
      const b = bounds();
      // centre the box: slide camera and target together along the screen's axes
      const tv = Math.tan(THREE.MathUtils.degToRad(cam.fov) / 2) * dist;
      camRight.setFromMatrixColumn(cam.matrixWorld, 0);
      camUp.setFromMatrixColumn(cam.matrixWorld, 1);
      shift
        .copy(camRight)
        .multiplyScalar(((b.x0 + b.x1) / 2) * tv * cam.aspect)
        .addScaledVector(camUp, ((b.y0 + b.y1) / 2) * tv);
      target.add(shift);
      const extent = Math.max((b.x1 - b.x0) / 2, (b.y1 - b.y0) / 2);
      dist *= 0.35 + 0.65 * (extent / fill);
    }
    cam.position.set(
      target.x + dist * Math.cos(el) * Math.sin(az),
      target.y + dist * Math.sin(el),
      target.z + dist * Math.cos(el) * Math.cos(az),
    );
    cam.lookAt(target);
    scene.fog = new THREE.Fog(L.bg, dist * 0.75, dist * 2.4);
    keyL.position.set(target.x - 20, target.y + 26, target.z + 12);
    keyL.target.position.copy(target);
    const r = Math.max(hw, hd) + 4;
    Object.assign(keyL.shadow.camera, { left: -r, right: r, top: r, bottom: -r, near: 1, far: 140 });
    keyL.shadow.camera.updateProjectionMatrix();
    rim.position.set(target.x + 12, 5, target.z - 30);
  }

  /* ---------- shape ---------- */
  function apply(next: PinShape, firstTime: boolean) {
    const resized = next.cols !== G.cols || next.rows !== G.rows || firstTime;
    shape = next;
    view = next.view;
    U.uSolid.value = next.solid ? 1 : 0;
    U.uHmax.value = Math.max(1, (next.view.height ?? 3.5) * 0.95);
    if (resized) {
      G = { cols: next.cols, rows: next.rows };
      allocate();
      azGoal = az = view.azimuth;
      elGoal = el = view.elevation;
    }
    from.set(resized ? new Float32Array(N) : shown);
    to.set(next.height);
    colFrom.set(resized ? linear(next.color ?? new Float32Array(N * 3).fill(-1)) : colTo);
    colTo.set(linear(next.color ?? new Float32Array(N * 3).fill(-1)));
    maskFrom.set(resized ? new Float32Array(N) : maskTo);
    maskTo.set(next.mask ?? new Float32Array(N));
    // the first rise spreads out from the middle; later moves sweep left to right, like the site's pins reshaping
    for (let j = 0; j < G.rows; j++)
      for (let i = 0; i < G.cols; i++) {
        const id = j * G.cols + i;
        const x = off[id * 2] / ((G.cols * S) / 2),
          z = off[id * 2 + 1] / ((G.rows * S) / 2);
        delay[id] = resized
          ? 0.75 * clamp(Math.hypot(x, z) / 1.42) + 0.25 * hash(i * 1.37, j * 2.11)
          : next.quick
            ? 0
            : 0.6 * ((x + 1) / 2) + 0.15 * hash(i, j);
      }
    moveT = 0;
    moveDur = reduce ? 0 : resized ? 1.5 : next.quick ? 0.2 : 0.75;
    if (next.plane) {
      const p = next.plane,
        w = (p.cols ?? G.cols) * S + 0.6,
        d = (p.rows ?? G.rows) * S + 0.6;
      plane.scale.set(w, d, 1);
      plane.position.set(0, p.y, 0);
      edge.geometry.dispose();
      edge.geometry = new THREE.BufferGeometry().setFromPoints([
        new THREE.Vector3(-w / 2, p.y, -d / 2),
        new THREE.Vector3(w / 2, p.y, -d / 2),
        new THREE.Vector3(w / 2, p.y, d / 2),
        new THREE.Vector3(-w / 2, p.y, d / 2),
      ]);
      plane.visible = edge.visible = true;
    } else plane.visible = edge.visible = false;
    buildLabels(next.labels ?? []);
    W = 0;
    measure();
    place();
    wake();
  }

  /* ---------- labels pinned to the shape ---------- */
  type Placed = { el: HTMLElement; l: PinLabel };
  let placed: Placed[] = [];
  function buildLabels(list: PinLabel[]) {
    // a live chart sends the same labels many times a second: keep the elements, change only their text, so
    // they don't fade out and back in on every update
    if (placed.length === list.length && list.every((l, k) => placed[k].l.accent === l.accent && placed[k].l.minor === l.minor)) {
      placed = placed.map(({ el }, k) => {
        const span = el.querySelector("span");
        if (span && span.textContent !== list[k].text) span.textContent = list[k].text;
        return { el, l: list[k] };
      });
      return;
    }
    o.labels.replaceChildren();
    placed = list.map((l) => {
      const el = document.createElement("div");
      el.className = `pin-label${l.accent ? " accent" : ""}${l.minor ? " minor" : ""}`;
      const dot = document.createElement("i");
      const span = document.createElement("span");
      span.textContent = l.text;
      el.append(dot, span);
      o.labels.append(el);
      return { el, l };
    });
  }
  function moveLabels(rise: number) {
    for (const { el, l } of placed) {
      const x = (l.i - (G.cols - 1) / 2) * S,
        z = (l.j - (G.rows - 1) / 2) * S;
      const id = clamp(Math.round(l.j), 0, G.rows - 1) * G.cols + clamp(Math.round(l.i), 0, G.cols - 1);
      const y = l.y ?? (shown[id] ?? 0) + 0.25;
      v3.set(x, y, z).project(cam);
      const sx = (v3.x * 0.5 + 0.5) * W,
        sy = (-v3.y * 0.5 + 0.5) * H;
      const on = v3.z < 1 && sx > -40 && sx < W + 40 && sy > -10 && sy < H + 10 && (rise > 0.6 || el.classList.contains("on"));
      el.style.transform = `translate(${sx.toFixed(1)}px, ${sy.toFixed(1)}px)`;
      el.classList.toggle("on", on);
    }
  }

  /* ---------- pointer: light, ripples, a shockwave on click, drag to turn ---------- */
  const P = {
    x: 0,
    y: 0,
    in: false,
    lx: null as number | null,
    lz: null as number | null,
    gx: 0,
    gz: 0,
    pulse: 0,
    lastRead: "",
    gi: -1,
    gj: -1,
  };
  const drag = { on: false, x: 0, y: 0, az: 0, el: 0, moved: 0, id: -1 };
  const ray = new THREE.Raycaster(),
    ndc = new THREE.Vector2(),
    hit = new THREE.Vector3(),
    floor = new THREE.Plane(new THREE.Vector3(0, 1, 0), 0);
  let stampT = -99;

  canvas.addEventListener(
    "pointermove",
    (e) => {
      const r = canvas.getBoundingClientRect();
      P.x = e.clientX - r.left;
      P.y = e.clientY - r.top;
      P.in = true;
      if (drag.on && e.pointerId === drag.id) {
        const dx = e.clientX - drag.x,
          dy = e.clientY - drag.y;
        drag.moved = Math.max(drag.moved, Math.hypot(dx, dy));
        const lim = view.turn ?? 0.9;
        azGoal = clamp(drag.az - dx * 0.006, view.azimuth - lim, view.azimuth + lim);
        if (e.pointerType === "mouse") elGoal = clamp(drag.el + dy * 0.004, 0.18, 1.25);
      }
      wake();
    },
    sig,
  );
  canvas.addEventListener(
    "pointerleave",
    (e) => {
      P.in = false;
      P.lx = P.lz = null;
      // on a touch screen the reading from the last tap stays until the next one
      if (e.pointerType === "mouse") {
        o.onRead(null);
        P.lastRead = "";
      }
      wake();
    },
    sig,
  );
  canvas.addEventListener(
    "pointerdown",
    (e) => {
      drag.on = true;
      drag.id = e.pointerId;
      drag.x = e.clientX;
      drag.y = e.clientY;
      drag.az = azGoal;
      drag.el = elGoal;
      drag.moved = 0;
      if (e.pointerType === "mouse") canvas.setPointerCapture(e.pointerId);
      wake();
    },
    sig,
  );
  const endDrag = (e: PointerEvent) => {
    if (!drag.on || e.pointerId !== drag.id) return;
    drag.on = false;
    if (drag.moved < 5) {
      P.pulse = 1;
      if (o.onPick && P.gi >= 0) o.onPick(P.gi, P.gj);
    }
    wake();
  };
  canvas.addEventListener("pointerup", endDrag, sig);
  canvas.addEventListener(
    "pointercancel",
    (e) => {
      if (e.pointerId === drag.id) drag.on = false;
    },
    sig,
  );
  canvas.addEventListener("dblclick", () => resetView(), sig);

  function resetView() {
    azGoal = view.azimuth;
    elGoal = view.elevation;
    wake();
  }

  function stamp(gx: number, gz: number, R: number, hAmt: number, vAmt: number) {
    const x0 = Math.max(1, Math.floor(gx - R * 2)),
      x1 = Math.min(G.cols - 2, Math.ceil(gx + R * 2));
    const z0 = Math.max(1, Math.floor(gz - R * 2)),
      z1 = Math.min(G.rows - 2, Math.ceil(gz + R * 2));
    for (let z = z0; z <= z1; z++)
      for (let x = x0; x <= x1; x++) {
        const d2 = ((x - gx) ** 2 + (z - gz) ** 2) / (R * R);
        if (d2 > 4) continue;
        const g = Math.exp(-d2 * 1.5),
          id = z * G.cols + x;
        if (hAmt * g > heat[id]) heat[id] = hAmt * g;
        if (vAmt) wv[id] += vAmt * g * Math.max(0, 1 - Math.abs(wh[id]) * 1.6);
      }
  }

  function pointer() {
    if (!P.in || !W) return;
    ndc.set((P.x / W) * 2 - 1, -((P.y / H) * 2 - 1));
    ray.setFromCamera(ndc, cam);
    // read against a level a little above the floor, where most pins' tops are
    floor.constant = -Math.min(1.2, (view.height ?? 3.5) * 0.25);
    if (!ray.ray.intersectPlane(floor, hit)) return;
    const gx = hit.x / S + (G.cols - 1) / 2,
      gz = hit.z / S + (G.rows - 1) / 2;
    const inside = gx > -0.5 && gx < G.cols - 0.5 && gz > -0.5 && gz < G.rows - 0.5;
    P.gi = inside ? Math.round(gx) : -1;
    P.gj = inside ? Math.round(gz) : -1;
    const text = inside && shape.read ? shape.read(Math.round(gx), Math.round(gz)) : null;
    if ((text ?? "") !== P.lastRead) {
      P.lastRead = text ?? "";
      o.onRead(text);
    }
    if (P.lx === null || P.lz === null) {
      P.lx = gx;
      P.lz = gz;
    }
    const dx = gx - P.lx,
      dz = gz - P.lz,
      dist = Math.hypot(dx, dz),
      R = shape.light ?? 2.6;
    const steps = Math.min(14, Math.max(1, Math.ceil(dist / 1.5)));
    if (dist > 0.02 || P.pulse) stampT = T;
    for (let s = 1; s <= steps; s++)
      stamp(
        P.lx + (dx * s) / steps,
        P.lz + (dz * s) / steps,
        R,
        0.85,
        reduce ? 0 : Math.min(0.05, dist * 0.01) / steps,
      );
    P.lx = gx;
    P.lz = gz;
    if (P.pulse && !reduce) stamp(gx, gz, R * 0.9, 1, 0.35);
  }

  /* ---------- one step of motion: data moves, glow fades, ripples travel ---------- */
  let simAcc = 0;
  function step(dt: number): boolean {
    let busy = false;
    // data
    if (moveT < 1 + 1e-6) {
      moveT = moveDur ? Math.min(1.0001, moveT + dt / moveDur) : 1.0001;
      const span = 0.45;
      const hs = aH.array as Float32Array,
        cs = aC.array as Float32Array,
        ms = aM.array as Float32Array;
      for (let i = 0; i < N; i++) {
        const t = smooth(clamp((moveT - delay[i] * (1 - span)) / span));
        shown[i] = from[i] + (to[i] - from[i]) * t;
        hs[i] = shown[i];
        ms[i] = maskFrom[i] + (maskTo[i] - maskFrom[i]) * t;
        const k = i * 3;
        if (colTo[k] < 0) cs[k] = cs[k + 1] = cs[k + 2] = -1;
        else if (colFrom[k] < 0) {
          cs[k] = colTo[k];
          cs[k + 1] = colTo[k + 1];
          cs[k + 2] = colTo[k + 2];
        } else for (let c = 0; c < 3; c++) cs[k + c] = colFrom[k + c] + (colTo[k + c] - colFrom[k + c]) * t;
      }
      aH.needsUpdate = aC.needsUpdate = aM.needsUpdate = true;
      busy = true;
    }
    // view
    const daz = azGoal - az,
      del = elGoal - el;
    if (Math.abs(daz) > 1e-4 || Math.abs(del) > 1e-4) {
      const k = reduce ? 1 : 1 - Math.exp(-dt * 9);
      az += daz * k;
      el += del * k;
      place();
      busy = true;
    }
    // pointer light and waves
    pointer();
    P.pulse = 0;
    let warm = false;
    const hd = Math.exp(-dt * 1.6);
    for (let i = 0; i < N; i++) {
      heat[i] *= hd;
      if (heat[i] > 0.004) warm = true;
      else heat[i] = 0;
    }
    if (T - stampT < 5 && !reduce) {
      simAcc = Math.min(simAcc + dt, 0.05);
      for (let n = 0; simAcc >= 1 / 60 && n < 2; n++) {
        simAcc -= 1 / 60;
        for (let j = 1; j < G.rows - 1; j++) {
          const a = j * G.cols + 1,
            b = a + G.cols - 2;
          for (let i = a; i < b; i++)
            wv[i] = (wv[i] + ((wh[i - 1] + wh[i + 1] + wh[i - G.cols] + wh[i + G.cols]) * 0.25 - wh[i]) * 0.9) * 0.965;
        }
        for (let i = 0; i < N; i++) wh[i] = clamp(wh[i] + wv[i], -WAVE_MAX, WAVE_MAX);
      }
      warm = true;
    } else if (T - stampT >= 5) {
      wh.fill(0);
      wv.fill(0);
    }
    const ss = aS.array as Float32Array;
    for (let i = 0; i < N; i++) {
      ss[i * 2] = heat[i];
      ss[i * 2 + 1] = wh[i] * Math.min(1, shown[i] * 2 + 0.15);
    }
    aS.needsUpdate = true;
    return busy || warm || drag.on || P.in;
  }

  /* ---------- the loop runs only while the chart is on screen and something moves ---------- */
  let T = 0,
    last = 0,
    raf = 0,
    visible = false,
    dead = false;
  function frame(now: number) {
    raf = 0;
    if (dead) return;
    const dt = last ? Math.min(0.05, (now - last) / 1000) : 1 / 60;
    last = now;
    T += dt;
    if (measure()) place();
    const more = step(dt);
    if (composer) composer.render();
    else renderer.render(scene, cam);
    moveLabels(moveT);
    if (more && visible) raf = requestAnimationFrame(frame);
    else last = 0;
  }
  function wake() {
    if (!raf && visible && !dead) raf = requestAnimationFrame(frame);
  }

  const io = new IntersectionObserver(
    (entries) => {
      visible = entries.some((e) => e.isIntersecting);
      if (visible) wake();
    },
    { rootMargin: "80px" },
  );
  io.observe(canvas);
  const ro = new ResizeObserver(() => {
    W = 0;
    wake();
  });
  ro.observe(canvas);

  canvas.addEventListener(
    "webglcontextlost",
    (e) => {
      e.preventDefault();
      o.onFail();
    },
    sig,
  );

  apply(first, true);

  function stop() {
    dead = true;
    if (raf) cancelAnimationFrame(raf);
    ac.abort();
    io.disconnect();
    ro.disconnect();
    o.labels.replaceChildren();
    geo.dispose();
    box.dispose();
    pinMat.dispose();
    depthMat.dispose();
    groundMat.dispose();
    ground.geometry.dispose();
    planeMat.dispose();
    plane.geometry.dispose();
    edgeMat.dispose();
    edge.geometry.dispose();
    envTex.dispose();
    pmrem.dispose();
    composer?.dispose();
    renderer.dispose();
  }

  return { set: (s) => apply(s, false), resetView, stop };
}
