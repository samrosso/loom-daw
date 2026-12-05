/** Reads design tokens and text style from CSS, once. */
import type { PartRect } from "@/live/overlay/LiveOverlay";

/** Experiment switches, set through window.__loomLiveOverlay.tune. */
export const perfFlags = {
  noText: false,
  noRoundClip: false,
  /** Compositor pan and zoom, see lib/compositedViewport.ts. */
  panAnimation: true,
  /** Node drags repaint only around moved nodes. */
  movePartial: true,
};

const colorCache = new Map<string, string>();

// Canvas gamut-maps oklch() by reducing chroma, looking paler.
// The DOM clips instead, so convert and clip here.
function oklchToRgb(raw: string, alpha: number | undefined): string {
  const [lRaw, cRaw, hRaw] = raw.split(/\s+/);
  const L = lRaw.endsWith("%") ? parseFloat(lRaw) / 100 : parseFloat(lRaw);
  const C = parseFloat(cRaw) || 0;
  const H = ((parseFloat(hRaw) || 0) * Math.PI) / 180;
  const a = C * Math.cos(H);
  const b = C * Math.sin(H);
  const l = (L + 0.3963377774 * a + 0.2158037573 * b) ** 3;
  const m = (L - 0.1055613458 * a - 0.0638541728 * b) ** 3;
  const s = (L - 0.0894841775 * a - 1.291485548 * b) ** 3;
  const lin = [
    4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
    -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
    -0.0041960863 * l - 0.7034186147 * m + 1.707614701 * s,
  ];
  const enc = lin.map((v) => {
    const c01 = Math.min(1, Math.max(0, v));
    return Math.round((c01 <= 0.0031308 ? 12.92 * c01 : 1.055 * c01 ** (1 / 2.4) - 0.055) * 255);
  });
  return alpha === undefined ? `rgb(${enc[0]} ${enc[1]} ${enc[2]})` : `rgb(${enc[0]} ${enc[1]} ${enc[2]} / ${alpha})`;
}

/** Forgets resolved colors after tokens change. */
export function invalidateTokenColors(): void {
  colorCache.clear();
}

/** `--loom-color-<name>` as a canvas color. Tokens are L% C H. */
export function tokenColor(name: string, alpha?: number): string {
  const key = alpha === undefined ? name : `${name}/${alpha}`;
  let value = colorCache.get(key);
  if (value === undefined) {
    const raw = getComputedStyle(document.documentElement).getPropertyValue(`--loom-color-${name}`).trim();
    value = oklchToRgb(raw, alpha);
    colorCache.set(key, value);
  }
  return value;
}

let rootFontPx = 0;

/** A `--loom-*` length token in px. */
export function tokenPx(name: string): number {
  const raw = getComputedStyle(document.documentElement).getPropertyValue(`--loom-${name}`).trim();
  const n = parseFloat(raw);
  if (raw.endsWith("rem")) {
    if (rootFontPx === 0) rootFontPx = parseFloat(getComputedStyle(document.documentElement).fontSize) || 16;
    return n * rootFontPx;
  }
  return n;
}

export interface TextStyle {
  font: string;
  color: string;
  align: CanvasTextAlign;
  letterSpacing: string;
  /** Font metrics in px, matching the DOM baseline. */
  ascent: number;
  descent: number;
}

const textCache = new WeakMap<Element, TextStyle>();
let measureCtx: CanvasRenderingContext2D | null = null;

/** Computed text style, read once per element. */
export function textStyleOf(el: Element): TextStyle {
  let st = textCache.get(el);
  if (st === undefined) {
    const cs = getComputedStyle(el);
    const font = `${cs.fontStyle} ${cs.fontWeight} ${cs.fontSize} ${cs.fontFamily}`;
    measureCtx ??= document.createElement("canvas").getContext("2d");
    let ascent = parseFloat(cs.fontSize) * 0.8;
    let descent = parseFloat(cs.fontSize) * 0.2;
    if (measureCtx !== null) {
      measureCtx.font = font;
      const m = measureCtx.measureText("Mg");
      ascent = m.fontBoundingBoxAscent ?? ascent;
      descent = m.fontBoundingBoxDescent ?? descent;
    }
    const ta = cs.textAlign;
    st = {
      font,
      color: cs.color,
      align: ta === "right" || ta === "end" ? "right" : ta === "center" ? "center" : "left",
      letterSpacing: cs.letterSpacing === "normal" ? "0px" : cs.letterSpacing,
      ascent,
      descent,
    };
    textCache.set(el, st);
  }
  return st;
}

/** Draws text with the element's own CSS style and centering. */
export function drawTextIn(ctx: CanvasRenderingContext2D, part: PartRect, text: string, color?: string, padLeft = 0): void {
  if (part.el === null || part.w <= 0 || perfFlags.noText) return;
  const st = textStyleOf(part.el);
  ctx.font = st.font;
  ctx.letterSpacing = st.letterSpacing;
  ctx.fillStyle = color ?? st.color;
  ctx.textAlign = st.align;
  ctx.textBaseline = "alphabetic";
  const x = st.align === "right" ? part.x + part.w : st.align === "center" ? part.x + part.w / 2 : part.x + padLeft;
  ctx.fillText(text, x, part.y + part.h / 2 + (st.ascent - st.descent) / 2);
}

/** Rounded-rect path, like the DOM's border-radius clip. */
export function roundRectPath(ctx: CanvasRenderingContext2D, x: number, y: number, w: number, h: number, r: number): void {
  ctx.beginPath();
  if (perfFlags.noRoundClip) ctx.rect(x, y, w, h);
  else ctx.roundRect(x, y, w, h, Math.min(r, w / 2, h / 2));
}

/**
 * Drop-shadow glow in layout px. Canvas blur ignores transforms,
 * so scale to match CSS box-shadow.
 */
export function glow(ctx: CanvasRenderingContext2D, color: string, blur: number): void {
  ctx.shadowColor = color;
  ctx.shadowBlur = blur * ctx.getTransform().a;
}

export function noGlow(ctx: CanvasRenderingContext2D): void {
  ctx.shadowColor = "transparent";
  ctx.shadowBlur = 0;
}

const borderCache = new WeakMap<Element, { l: number; t: number; r: number; b: number }>();

/** A bordered part's rect inside its CSS border. */
export function insideBorder(part: PartRect): { x: number; y: number; w: number; h: number } {
  if (part.el === null) return { x: part.x, y: part.y, w: part.w, h: part.h };
  let b = borderCache.get(part.el);
  if (b === undefined) {
    const cs = getComputedStyle(part.el);
    b = {
      l: parseFloat(cs.borderLeftWidth) || 0,
      t: parseFloat(cs.borderTopWidth) || 0,
      r: parseFloat(cs.borderRightWidth) || 0,
      b: parseFloat(cs.borderBottomWidth) || 0,
    };
    borderCache.set(part.el, b);
  }
  return { x: part.x + b.l, y: part.y + b.t, w: part.w - b.l - b.r, h: part.h - b.t - b.b };
}
