/**
 * The Signal Field — an ambient WebGL2 background layer that renders every
 * live cable as a soft fluid dye emitted from the wire: color born at the
 * centerline, drifting and curling away in a slowly-rotating global flow
 * and dissolving into the black canvas as it goes, rather than only
 * glowing the wire itself (LevelEdge.tsx's job, unchanged). Mounted in
 * Canvas.tsx between `<Background>` and the edges/nodes.
 *
 * Volume/activity is represented as per-segment EMISSION STRENGTH, not raw
 * brightness - see shader.ts's dyeField() for the per-pixel model. To make
 * even a short burst stay visible for a moment instead of vanishing the
 * instant the signal does, this file tracks a per-edge peak-hold emission
 * strength (decaying over DYE_TRAILING_TIME_CONSTANT_SECONDS) rather than
 * feeding the shader raw instantaneous activity.
 *
 * Two update rates run independently on purpose:
 *  - Geometry (each edge's sampled curve) rebuilds only when node
 *    positions/topology change (a `useEffect` keyed on the store's
 *    `nodes`/`edges` arrays), since dragging a node is the only thing
 *    that actually moves a cable.
 *  - Activity (level/rms/note/controlValue) is read directly off the live
 *    store (`liveStore.get`) and the view transform (pan/zoom) off React
 *    Flow's store, inside a `requestAnimationFrame` loop, so the field
 *    animates at display refresh rate even though the underlying data
 *    only updates at the native bridge's ~30Hz `meter-update` tick — see
 *    this feature's design doc for why.
 *
 * The cost of a frame is bounded two ways. The canvas backing store is only
 * FIELD_RESOLUTION_SCALE of the CSS size (the compositor stretches it), and
 * each frame the segments are binned into screen tiles (tileBins.ts) so a
 * pixel's shader loop covers only the few segments that can reach it.
 *
 * No React re-renders happen because of the animation loop itself or a
 * pan/zoom; the only things that trigger a re-render are topology changes
 * and the enabled/intensity settings toggling.
 */
import { useEffect, useMemo, useRef } from "react";
import { useReactFlow, useStoreApi, type InternalNode, type Handle, type Position } from "@xyflow/react";
import { useGraphStore, type LoomNode, type LoomEdge } from "@/store";
import { liveStore } from "@/live/liveStore";
import { BEAT_FIELD, beatDrew, cancelBeat, requestBeat } from "@/live/frameBeat";
import { PORT_COLORS } from "@/lib/portColors";
import { portKindOfPortMap } from "@/lib/edgeSplice";
import type { NodeDescriptor, PortKind } from "@/types";
import {
  bezierControlPointsFromPath,
  sampleCubicBezier,
  cumulativeArcLengths,
  BEZIER_SAMPLE_STEPS,
  type Point,
} from "@/signalField/geometry";
import { clamp01, hexToRgb01, type Rgb } from "@/signalField/color";
import {
  createFullscreenTriangleBuffer,
  createIntegerTexture,
  createProgram,
  createSegmentDataTexture,
  uploadSegmentData,
  uploadTileBins,
} from "@/signalField/glUtils";
import { TileBinner } from "@/signalField/tileBins";
import { FIELD_BACKGROUND, FRAGMENT_SHADER_SOURCE, VERTEX_SHADER_SOURCE } from "@/signalField/shader";
import {
  DYE_AUDIO_INTENSITY_EXPONENT,
  DYE_EMISSION_EPSILON,
  DYE_HALO_SLACK,
  DYE_SCROLL_SPEED_MAX,
  DYE_SCROLL_SPEED_MIN,
  DYE_SPEED_TIME_CONSTANT_SECONDS,
  DYE_TRAILING_TIME_CONSTANT_SECONDS,
  FIELD_LIST_WIDTH,
  FIELD_MAX_LIST_ENTRIES,
  FIELD_RESOLUTION_SCALE,
  HALO_RADIUS_FLOW_UNITS,
  MAX_SEGMENTS,
  SEGMENT_TEXTURE_ROWS,
} from "@/signalField/constants";

interface EdgeSegments {
  edgeId: number;
  kind: PortKind;
  baseColor: Rgb;
  points: Point[];
  // Arc length from the curve's own start to each of `points`, so the
  // shader's along-wire cloud noise phase can use a true cumulative
  // distance instead of each chord's own local 0..length range, keeping
  // plume texture independent of chord length - see cumulativeArcLengths'
  // comment.
  cumulativeLengths: number[];
}

// Per-kind mapping into the shader's two scalar drivers - see
// computeSegmentActivity. One shader, one plume model for every kind; the
// branches differ only in what drives the along-wire SCROLL SPEED (dominant
// frequency for Audio, note pitch for MIDI, rate-of-change for Control) and
// what drives the plume WIDTH + brightness (RMS / velocity / |value|). The
// dye color is no longer signal-driven - it is always the wire's own port
// color.
const MIDI_SPEED_NOTE_LO = 24; // C0 -> slowest scroll
const MIDI_SPEED_NOTE_HI = 96; // C6 -> fastest scroll
const CONTROL_DELTA_SPEED_GAIN = 6.0; // |per-frame delta value| -> 0..1 speed driver

function handleAbsolutePosition(
  node: InternalNode<LoomNode>,
  handleId: string | null,
  type: "source" | "target",
): { x: number; y: number; position: Position } | null {
  const handles: Handle[] | null | undefined =
    type === "source" ? node.internals.handleBounds?.source : node.internals.handleBounds?.target;
  if (!handles || handles.length === 0) return null;

  const handle = (handleId != null ? handles.find((h) => h.id === handleId) : undefined) ?? handles[0];
  if (!handle) return null;

  return {
    x: node.internals.positionAbsolute.x + handle.x + handle.width / 2,
    y: node.internals.positionAbsolute.y + handle.y + handle.height / 2,
    position: handle.position,
  };
}

// One edge's sampled curve, keyed by the endpoint handles it was built from.
interface CachedEdgeSegments {
  sourceX: number;
  sourceY: number;
  sourcePosition: Position;
  targetX: number;
  targetY: number;
  targetPosition: Position;
  segments: EdgeSegments;
}

// The geometry effect reruns on every store `nodes` change, and a node drag
// changes `nodes` on every pointer move. Resampling every wire each time made
// a drag cost O(all edges) bezier builds per frame. The cache keeps any edge
// whose two endpoint handles and port kind are unchanged, so a drag only
// resamples the wires on the nodes actually moving. Returns the new cache,
// holding only the edges still present.
function buildEdgeSegments(
  edges: LoomEdge[],
  nodesById: Map<number, NodeDescriptor>,
  getInternalNode: (id: string) => InternalNode<LoomNode> | undefined,
  cache: Map<number, CachedEdgeSegments>,
): { segments: EdgeSegments[]; cache: Map<number, CachedEdgeSegments> } {
  const result: EdgeSegments[] = [];
  const nextCache = new Map<number, CachedEdgeSegments>();

  for (const edge of edges) {
    if (!edge.data) continue;

    const sourceNode = getInternalNode(edge.source);
    const targetNode = getInternalNode(edge.target);
    if (!sourceNode || !targetNode) continue;

    const source = handleAbsolutePosition(sourceNode, edge.sourceHandle ?? null, "source");
    const target = handleAbsolutePosition(targetNode, edge.targetHandle ?? null, "target");
    if (!source || !target) continue;

    const edgeId = Number(edge.id);
    const kind = portKindOfPortMap(nodesById, edge.data.fromNode, edge.data.fromPort) ?? "audio";

    const cached = cache.get(edgeId);
    if (
      cached &&
      cached.segments.kind === kind &&
      cached.sourceX === source.x &&
      cached.sourceY === source.y &&
      cached.sourcePosition === source.position &&
      cached.targetX === target.x &&
      cached.targetY === target.y &&
      cached.targetPosition === target.position
    ) {
      result.push(cached.segments);
      nextCache.set(edgeId, cached);
      continue;
    }

    const controlPoints = bezierControlPointsFromPath(
      source.x,
      source.y,
      source.position,
      target.x,
      target.y,
      target.position,
    );
    if (!controlPoints) continue;

    const points = sampleCubicBezier(controlPoints[0], controlPoints[1], controlPoints[2], controlPoints[3], BEZIER_SAMPLE_STEPS);
    const segments: EdgeSegments = {
      edgeId,
      kind,
      baseColor: hexToRgb01(PORT_COLORS[kind]),
      points,
      cumulativeLengths: cumulativeArcLengths(points),
    };
    result.push(segments);
    nextCache.set(edgeId, {
      sourceX: source.x,
      sourceY: source.y,
      sourcePosition: source.position,
      targetX: target.x,
      targetY: target.y,
      targetPosition: target.position,
      segments,
    });
  }

  return { segments: result, cache: nextCache };
}

interface SegmentActivity {
  // Peak-hold input driving both plume half-width and brightness (volume /
  // velocity / |value|), 0..1.
  intensity: number;
  // Fixed dye color: the wire's own port color, every kind.
  color: Rgb;
  // 0..1 driver for the along-wire scroll speed (frequency / pitch /
  // rate-of-change). Mapped to flow units/s in the render loop.
  speed: number;
}

// Deterministic per-edge hash seed, folded into the shader's along-wire
// cloud noise so two edges whose curves happen to pass through the same
// region don't share an identical-looking plume texture - an
// irrational-ish multiplier scatters consecutive edge ids well without
// needing any stored random state.
function edgeHashSeedFor(edgeId: number): number {
  return edgeId * 2.399963;
}

function computeSegmentActivity(
  seg: EdgeSegments,
  meterIntensity: number,
  prevControlValue: number,
): SegmentActivity {
  const id = seg.edgeId;
  const color = seg.baseColor; // fixed: the wire's own port color, every kind

  if (seg.kind === "midi") {
    const level = liveStore.get("edgeLevels", id) ?? 0;
    const intensity = clamp01(level * meterIntensity);
    const note = liveStore.get("edgeMidiNotes", id);
    // Pitch drives scroll speed: low note crawls, high note races.
    const speed =
      note !== undefined
        ? clamp01((note - MIDI_SPEED_NOTE_LO) / (MIDI_SPEED_NOTE_HI - MIDI_SPEED_NOTE_LO))
        : 0;
    return { intensity, color, speed };
  }

  if (seg.kind === "control") {
    const value = liveStore.get("edgeControlValues", id) ?? 0;
    const intensity = clamp01(Math.abs(value) * meterIntensity);
    // No frequency for a Control signal - use its rate of change. A fast
    // sweep scrolls fast, a value at rest does not scroll. The per-frame
    // delta is peak-held in the render loop, which makes this robust to the
    // 30Hz-vs-refresh sampling mismatch.
    const speed = clamp01(Math.abs(value - prevControlValue) * CONTROL_DELTA_SPEED_GAIN);
    return { intensity, color, speed };
  }

  // Audio. A concave exponent (<1) compresses the linear RMS response so a
  // quiet cable still shows a thin plume instead of nothing — see
  // DYE_AUDIO_INTENSITY_EXPONENT. Scroll speed is the normalized
  // dominant-tone estimate: low frequency scrolls slowly.
  const left = liveStore.get("edgeRmsLeft", id) ?? 0;
  const right = liveStore.get("edgeRmsRight", id) ?? 0;
  const linear = clamp01(((left + right) / 2) * meterIntensity);
  const intensity = Math.pow(linear, DYE_AUDIO_INTENSITY_EXPONENT);
  const speed = clamp01(liveStore.get("edgeDominantTone", id) ?? 0);
  return { intensity, color, speed };
}

interface GlState {
  gl: WebGL2RenderingContext;
  program: WebGLProgram;
  vertexBuffer: WebGLBuffer;
  segmentTexture: WebGLTexture;
  // Recreated when the tile grid changes size (see applyBufferSize).
  headerTexture: WebGLTexture;
  headerTilesX: number;
  headerTilesY: number;
  listTexture: WebGLTexture;
  uniforms: {
    bufferSize: WebGLUniformLocation;
    scale: WebGLUniformLocation;
    pan: WebGLUniformLocation;
    zoom: WebGLUniformLocation;
    time: WebGLUniformLocation;
  };
}

function mustGetUniformLocation(gl: WebGL2RenderingContext, program: WebGLProgram, name: string): WebGLUniformLocation {
  const location = gl.getUniformLocation(program, name);
  if (!location) throw new Error(`Signal Field: uniform "${name}" not found (dead-stripped or misspelled?)`);
  return location;
}

const FIELD_BACKGROUND_CSS = `rgb(${Math.round(FIELD_BACKGROUND * 255)} ${Math.round(FIELD_BACKGROUND * 255)} ${Math.round(FIELD_BACKGROUND * 255)})`;

// The canvas is opaque (alpha: false), so the browser composites it without
// blending a window-sized transparent layer. An opaque buffer starts black and
// is black again after every resize, so "empty" means the app background.
function clearToBackground(gl: WebGL2RenderingContext): void {
  gl.viewport(0, 0, gl.drawingBufferWidth, gl.drawingBufferHeight);
  gl.clearColor(FIELD_BACKGROUND, FIELD_BACKGROUND, FIELD_BACKGROUND, 1);
  gl.clear(gl.COLOR_BUFFER_BIT);
}

function setupGl(canvas: HTMLCanvasElement): GlState | null {
  const gl = canvas.getContext("webgl2", {
    alpha: false,
    antialias: false,
    depth: false,
    stencil: false,
  });
  if (!gl) return null;
  clearToBackground(gl);

  const program = createProgram(gl, VERTEX_SHADER_SOURCE, FRAGMENT_SHADER_SOURCE);
  const vertexBuffer = createFullscreenTriangleBuffer(gl);
  const segmentTexture = createSegmentDataTexture(gl);
  const headerTexture = createIntegerTexture(gl, gl.R32UI, 1, 1);
  const listTexture = createIntegerTexture(gl, gl.R16UI, FIELD_LIST_WIDTH, FIELD_MAX_LIST_ENTRIES / FIELD_LIST_WIDTH);

  // Texture units never change: segment data 0, tile header 1, tile list 2.
  gl.useProgram(program);
  gl.uniform1i(mustGetUniformLocation(gl, program, "uSegmentData"), 0);
  gl.uniform1i(mustGetUniformLocation(gl, program, "uTileHeader"), 1);
  gl.uniform1i(mustGetUniformLocation(gl, program, "uTileList"), 2);

  return {
    gl,
    program,
    vertexBuffer,
    segmentTexture,
    headerTexture,
    headerTilesX: 1,
    headerTilesY: 1,
    listTexture,
    uniforms: {
      bufferSize: mustGetUniformLocation(gl, program, "uBufferSize"),
      scale: mustGetUniformLocation(gl, program, "uScale"),
      pan: mustGetUniformLocation(gl, program, "uPan"),
      zoom: mustGetUniformLocation(gl, program, "uZoom"),
      time: mustGetUniformLocation(gl, program, "uTime"),
    },
  };
}

function setTexel(data: Float32Array, row: number, col: number, x: number, y: number, z: number, w: number): void {
  const i = (row * MAX_SEGMENTS + col) * 4;
  data[i] = x;
  data[i + 1] = y;
  data[i + 2] = z;
  data[i + 3] = w;
}

// The underlying activity data (levels/rms/notes/controlValues) only updates
// at the native bridge's ~30Hz meter tick, so redrawing a still view faster
// than that spends GPU time on frames whose only change is the slow
// curl-noise animation - imperceptible on a background layer. While the view
// is still, cap the fragment pass at about 15fps (every second tick): the
// plume is a soft, slow-moving glow, so halving the rate again from the old
// 30fps cap halves the field's GPU cost (measured: GPU process roughly
// 28% -> 23% of a core on the 98 node graph) with no visible stepping. The
// rAF loop still runs at display refresh so it stays responsive the instant
// activity or the viewport changes. A pan or zoom has its own, looser cap,
// see MOVING_RENDER_INTERVAL_MS. The small slack keeps a 60Hz display
// landing reliably on every fourth frame instead of occasionally skipping to
// every fifth on rAF jitter.
const MIN_RENDER_INTERVAL_MS = 1000 / 15 - 4;

// While the view pans or zooms, the field draws at about 30fps instead of the
// display rate. Uncapped, a pan ran the full-window fragment pass on every
// display frame, the GPU-process load that made canvas navigation cost audio
// dropouts on a loaded project. A frame skipped here does not lag the wires:
// the canvas is moved with a CSS transform that maps the last drawn view onto
// the current one (holdViewWithCss), which the compositor applies for free.
// Only a strip newly scrolled in at the window edge waits for the next draw,
// and it shows the field's own empty background meanwhile, see the wrapper
// div in the JSX. Same slack as above, so 60Hz lands on every second frame.
const MOVING_RENDER_INTERVAL_MS = 1000 / 30 - 4;

// A still view only draws on a frameBeat beat that the overlay or the wires
// painted on, or that follows a publish of the edge activity it reads, so the
// field lands on a frame the browser composites anyway instead of adding one of
// its own. When neither happens (every edge value constant) it still draws
// after this many intervals, so the peak-hold decay can finish and reach idle.
const UNSYNCED_FALLBACK_INTERVALS = 2;

// The activity channels computeSegmentActivity reads. A change in any of them
// is the tick the field is waiting to join.
const ACTIVITY_CHANNELS = ["edgeLevels", "edgeRmsLeft", "edgeMidiNotes", "edgeControlValues", "edgeDominantTone"] as const;

// Debug and harness surface, window.__loomSignalField. Counters accumulate
// until resetStats(); `last*` describe the most recent drawn frame.
interface FieldStats {
  // rAF callbacks that passed the throttle, and the subset that drew.
  frames: number;
  draws: number;
  idle: boolean;
  segments: number;
  scale: number;
  bufferWidth: number;
  bufferHeight: number;
  tiles: number;
  lastEntries: number;
  lastNonEmptyTiles: number;
  lastMaxPerTile: number;
  // Over every drawn frame since the last reset.
  avgPerNonEmptyTile: number;
  maxPerTile: number;
  overflow: number;
}

declare global {
  interface Window {
    __loomSignalField?: {
      stats(): FieldStats;
      resetStats(): void;
      /** Runtime switches for perf experiments. */
      tune(opts: { scale?: number; minIntervalMs?: number; movingIntervalMs?: number }): void;
    };
  }
}

export function SignalField() {
  const nodes = useGraphStore((s) => s.nodes);
  const edges = useGraphStore((s) => s.edges);
  const enabled = useGraphStore((s) => s.signalFieldEnabled);
  const flow = useStoreApi();
  const { getInternalNode } = useReactFlow<LoomNode, LoomEdge>();

  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const glStateRef = useRef<GlState | null>(null);
  const enabledRef = useRef(enabled);
  // Set by a resize or by switching the field on; the next frame draws without
  // waiting for the throttle or a synced beat.
  const forceDrawRef = useRef(true);
  // CSS size of the canvas, and the field buffer it is drawn at (CSS size
  // times the resolution scale, rounded).
  const sizeRef = useRef({ cssWidth: 0, cssHeight: 0, bufferWidth: 0, bufferHeight: 0 });
  const edgeSegmentsRef = useRef<EdgeSegments[]>([]);
  const edgeSegmentCacheRef = useRef(new Map<number, CachedEdgeSegments>());
  const textureDataRef = useRef(new Float32Array(MAX_SEGMENTS * SEGMENT_TEXTURE_ROWS * 4));
  const binnerRef = useRef(new TileBinner());
  const startTimeRef = useRef(performance.now());
  const lastFrameSecondsRef = useRef(0);
  // Wall-clock of the last frame that actually issued GL work, for the
  // ~30fps cap (MIN_RENDER_INTERVAL_MS).
  const lastRenderMsRef = useRef(0);
  // View transform the last frame was computed for; a change lifts the cap.
  const lastViewRef = useRef({ x: NaN, y: NaN, zoom: NaN });
  // True once the field has gone fully idle (no live segment emitting above
  // DYE_EMISSION_EPSILON) and the canvas has been cleared. While set, the
  // loop issues no draws at all; cleared again the moment activity returns.
  const idleRef = useRef(false);
  // Peak-hold-with-decay per edge, in activity units (same 0..1 scale as
  // computeSegmentActivity's own `intensity`). Written into the segment
  // texture's row-1 alpha as the per-segment emission strength the shader
  // multiplies every plume contribution by - fed this way instead of raw
  // instantaneous activity so a short burst keeps emitting dye for a
  // moment after the signal itself drops - see this file's own top comment.
  const emissionStrengthRef = useRef(new Map<number, number>());
  // Peak-hold-with-decay of the 0..1 scroll-speed driver per edge (same
  // shape as emissionStrengthRef, shorter time constant). Smooths the
  // 30Hz-vs-refresh jitter of Control's per-frame delta and lets a Control
  // jab ripple briefly faster, then settle.
  const speedHoldRef = useRef(new Map<number, number>());
  // Asks the render loop for a beat. A no-op until the loop's effect has run.
  const wakeRef = useRef<() => void>(() => {});
  // Last Control value seen per edge, for the rate-of-change -> speed map.
  const prevControlValueRef = useRef(new Map<number, number>());

  useEffect(() => {
    enabledRef.current = enabled;
    forceDrawRef.current = true;
    wakeRef.current();
  }, [enabled]);

  const nodesById = useMemo(() => new Map(nodes.map((n) => [n.data.id, n.data])), [nodes]);

  useEffect(() => {
    const built = buildEdgeSegments(edges, nodesById, getInternalNode, edgeSegmentCacheRef.current);
    edgeSegmentsRef.current = built.segments;
    edgeSegmentCacheRef.current = built.cache;
  }, [edges, nodesById, getInternalNode]);

  // GL setup - once for the component's lifetime. Toggling `enabled` never
  // tears this down; it just gates the render loop below, so flipping the
  // Settings checkbox back on doesn't pay context-creation cost again.
  //
  // Everything below is wrapped in try/catch deliberately: an uncaught
  // exception thrown from inside a useEffect callback - a WebGL2 context
  // that refuses to compile this shader on some driver, a browser quirk,
  // anything - was found (while building this feature) to wedge the whole
  // app, not just leave this one background effect blank. Concretely: with
  // a real, working GPU/driver, `scripts/selftest.ps1`'s scripted bridge
  // sequence ran to completion normally; forcing literally any exception
  // out of this effect (verified with a bare `throw`, independent of
  // anything WebGL-specific) made that same sequence hang indefinitely,
  // reproducibly. This is a purely decorative background layer - it must
  // never be able to take the rest of the app down with it, so every risky
  // call here is caught and degrades to "log a warning, stay disabled"
  // instead of ever throwing past this boundary.
  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return undefined;

    let state: GlState | null = null;
    try {
      state = setupGl(canvas);
    } catch (error) {
      console.warn("Signal Field: WebGL2 setup failed, background will stay plain", error);
      return undefined;
    }
    if (!state) {
      console.warn("Signal Field: WebGL2 unavailable, background will stay plain");
      return undefined;
    }
    const glState = state; // re-bind as `const` so the closures below can rely on its non-null type
    glStateRef.current = glState;
    const binner = binnerRef.current;

    const settings = {
      scale: FIELD_RESOLUTION_SCALE,
      minIntervalMs: MIN_RENDER_INTERVAL_MS,
      movingIntervalMs: MOVING_RENDER_INTERVAL_MS,
    };
    const counters = {
      frames: 0,
      draws: 0,
      lastEntries: 0,
      lastNonEmptyTiles: 0,
      lastMaxPerTile: 0,
      sumEntries: 0,
      sumNonEmptyTiles: 0,
      maxPerTile: 0,
      overflow: 0,
      segments: 0,
    };

    // Sizes the canvas backing store and the tile grid for the current CSS
    // size and resolution scale. Resizing clears the canvas, so the next
    // frame skips the throttle and redraws.
    const applyBufferSize = () => {
      const size = sizeRef.current;
      if (size.cssWidth <= 0 || size.cssHeight <= 0) return;
      size.bufferWidth = Math.max(1, Math.round(size.cssWidth * settings.scale));
      size.bufferHeight = Math.max(1, Math.round(size.cssHeight * settings.scale));
      canvas.width = size.bufferWidth;
      canvas.height = size.bufferHeight;
      // The resize blacked the buffer; repaint it now so no black frame shows
      // before the next beat redraws (or, when idle, never redraws).
      clearToBackground(glState.gl);

      binner.resize(size.bufferWidth, size.bufferHeight);
      if (binner.tilesX !== glState.headerTilesX || binner.tilesY !== glState.headerTilesY) {
        glState.gl.deleteTexture(glState.headerTexture);
        glState.headerTexture = createIntegerTexture(glState.gl, glState.gl.R32UI, binner.tilesX, binner.tilesY);
        glState.headerTilesX = binner.tilesX;
        glState.headerTilesY = binner.tilesY;
      }
      lastRenderMsRef.current = 0;
      forceDrawRef.current = true;
      wakeRef.current();
    };

    const resizeObserver = new ResizeObserver((entries) => {
      const entry = entries[0];
      if (!entry) return;
      const cssWidth = entry.contentRect.width;
      const cssHeight = entry.contentRect.height;
      if (cssWidth <= 0 || cssHeight <= 0) return;

      sizeRef.current.cssWidth = cssWidth;
      sizeRef.current.cssHeight = cssHeight;
      applyBufferSize();
    });
    resizeObserver.observe(canvas);

    window.__loomSignalField = {
      stats: () => {
        const size = sizeRef.current;
        return {
          frames: counters.frames,
          draws: counters.draws,
          idle: idleRef.current,
          segments: counters.segments,
          scale: settings.scale,
          bufferWidth: size.bufferWidth,
          bufferHeight: size.bufferHeight,
          tiles: binner.tilesX * binner.tilesY,
          lastEntries: counters.lastEntries,
          lastNonEmptyTiles: counters.lastNonEmptyTiles,
          lastMaxPerTile: counters.lastMaxPerTile,
          avgPerNonEmptyTile: counters.sumNonEmptyTiles > 0 ? counters.sumEntries / counters.sumNonEmptyTiles : 0,
          maxPerTile: counters.maxPerTile,
          overflow: counters.overflow,
        };
      },
      resetStats: () => {
        counters.frames = 0;
        counters.draws = 0;
        counters.sumEntries = 0;
        counters.sumNonEmptyTiles = 0;
        counters.maxPerTile = 0;
        counters.overflow = 0;
      },
      tune: (opts) => {
        if (opts.minIntervalMs !== undefined) settings.minIntervalMs = opts.minIntervalMs;
        if (opts.movingIntervalMs !== undefined) settings.movingIntervalMs = opts.movingIntervalMs;
        if (opts.scale !== undefined) {
          settings.scale = opts.scale;
          applyBufferSize();
        }
      },
    };

    // Per-frame work is wrapped the same defensive way as setup above - a
    // runtime GL error (e.g. a context lost mid-session) stops the loop
    // and logs once rather than throwing an uncaught exception 60 times a
    // second forever.
    let stopped = false;
    // True once the live store published edge activity since the last draw.
    let published = false;
    // The loop only asks for a beat when it has a reason to: a publish, a moved
    // view, a forced draw, or the next draw coming due while the plume is still
    // animating. A beat re-requested unconditionally would keep the main thread
    // running a full paint and layerize lifecycle at the display rate for frames
    // that draw nothing.
    let wakeTimer = 0;
    // True while the canvas shows an older view moved into place by CSS, so
    // the moving cap's own draw is still owed (the pan may have just ended).
    let viewHeld = false;
    const wake = () => {
      if (!stopped) requestBeat(BEAT_FIELD, renderFrame);
    };
    wakeRef.current = wake;
    const scheduleNextDraw = () => {
      window.clearTimeout(wakeTimer);
      wakeTimer = 0;
      if (stopped || !enabledRef.current || idleRef.current) return;
      const sinceMs = performance.now() - lastRenderMsRef.current;
      const intervalMs = settings.minIntervalMs;
      const dueInMs = viewHeld
        ? settings.movingIntervalMs - sinceMs
        : sinceMs < intervalMs
          ? intervalMs - sinceMs
          : intervalMs * UNSYNCED_FALLBACK_INTERVALS - sinceMs;
      wakeTimer = window.setTimeout(wake, Math.max(1, dueInMs));
    };
    // Maps the last drawn view onto the current one. A flow point f sat at
    // f * z0 + p0 on screen when drawn and belongs at f * z + p now, so the
    // canvas moves by translate(p - p0 * k) scale(k), with k = z / z0 and the
    // transform origin at the canvas's top-left (the flow's screen origin).
    const holdViewWithCss = (panX: number, panY: number, zoom: number) => {
      const drawn = lastViewRef.current;
      if (!Number.isFinite(drawn.zoom) || drawn.zoom <= 0) return;
      const k = zoom / drawn.zoom;
      canvas.style.transform = `translate(${panX - drawn.x * k}px, ${panY - drawn.y * k}px) scale(${k})`;
      viewHeld = true;
    };
    const releaseHeldView = () => {
      if (!viewHeld) return;
      canvas.style.transform = "";
      viewHeld = false;
    };
    let lastTransform = flow.getState().transform;
    const unsubscribers = [
      ...ACTIVITY_CHANNELS.map((channel) =>
        liveStore.subscribeChannel(channel, () => {
          published = true;
          if (enabledRef.current) wake();
        }),
      ),
      flow.subscribe((state) => {
        if (state.transform === lastTransform) return;
        lastTransform = state.transform;
        if (enabledRef.current) wake();
      }),
    ];
    const renderFrame = () => {
      if (stopped) return;
      renderOnce();
      scheduleNextDraw();
    };
    const renderOnce = () => {
      if (!enabledRef.current) {
        // Wipe any last-drawn frame once when the feature is switched off,
        // then idle - the canvas stays mounted (see this effect's comment),
        // so without this the last plume would freeze on screen.
        if (!idleRef.current) {
          clearToBackground(glState.gl);
          idleRef.current = true;
        }
        return;
      }

      const { cssWidth, cssHeight, bufferWidth, bufferHeight } = sizeRef.current;
      if (cssWidth <= 0 || cssHeight <= 0 || bufferWidth <= 0) return;

      // The view transform is read straight off React Flow's store, the same
      // value the viewport DOM was just given, so the field cannot trail the
      // wires by a React render. A moved view draws at the looser
      // MOVING_RENDER_INTERVAL_MS cap and is held in place by CSS between
      // draws; a still view draws at MIN_RENDER_INTERVAL_MS and also waits
      // for a beat the other layers share, see UNSYNCED_FALLBACK_INTERVALS.
      const [panX, panY, zoom] = flow.getState().transform;
      const lastView = lastViewRef.current;
      const viewMoved = panX !== lastView.x || panY !== lastView.y || zoom !== lastView.zoom;
      const nowMs = performance.now();
      // Read per beat, not per draw: a publish from an earlier beat must not
      // let a later beat that nothing else painted on through.
      const synced = published || beatDrew();
      published = false;
      if (!forceDrawRef.current) {
        const sinceMs = nowMs - lastRenderMsRef.current;
        if (viewMoved) {
          if (sinceMs < settings.movingIntervalMs) {
            holdViewWithCss(panX, panY, zoom);
            return;
          }
        } else {
          if (sinceMs < settings.minIntervalMs) return;
          if (!synced && sinceMs < settings.minIntervalMs * UNSYNCED_FALLBACK_INTERVALS) return;
        }
      }
      // From here the canvas is redrawn (or cleared) for the current view.
      releaseHeldView();
      forceDrawRef.current = false;
      lastRenderMsRef.current = nowMs;
      lastView.x = panX;
      lastView.y = panY;
      lastView.zoom = zoom;
      counters.frames++;

      try {
        const store = useGraphStore.getState();
        const meterIntensity = store.meterIntensity;
        const data = textureDataRef.current;

        const nowSeconds = (performance.now() - startTimeRef.current) / 1000;
        const dt = Math.max(nowSeconds - lastFrameSecondsRef.current, 0);
        lastFrameSecondsRef.current = nowSeconds;
        const emissionDecay = Math.exp(-dt / DYE_TRAILING_TIME_CONSTANT_SECONDS);
        const speedDecay = Math.exp(-dt / DYE_SPEED_TIME_CONSTANT_SECONDS);

        // Flow space -> field buffer pixels (y up, like gl_FragCoord). The
        // shader inverts exactly this with uPan/uZoom/uScale/uBufferSize, so
        // the bins and the plume stay pixel-locked at every zoom.
        const scaleX = bufferWidth / cssWidth;
        const scaleY = bufferHeight / cssHeight;
        const reachScale = zoom * Math.max(scaleX, scaleY);

        binner.begin();
        let segmentCount = 0;
        let maxEmission = 0;
        for (const seg of edgeSegmentsRef.current) {
          const segmentsInEdge = seg.points.length - 1;
          if (segmentCount + segmentsInEdge > MAX_SEGMENTS) break;

          const prevControlValue =
            prevControlValueRef.current.get(seg.edgeId) ?? (liveStore.get("edgeControlValues", seg.edgeId) ?? 0);
          const activity = computeSegmentActivity(seg, meterIntensity, prevControlValue);
          if (seg.kind === "control") {
            prevControlValueRef.current.set(seg.edgeId, liveStore.get("edgeControlValues", seg.edgeId) ?? 0);
          }

          const prevStrength = emissionStrengthRef.current.get(seg.edgeId) ?? 0;
          const emissionStrength = Math.max(activity.intensity, prevStrength * emissionDecay);
          emissionStrengthRef.current.set(seg.edgeId, emissionStrength);
          if (emissionStrength > maxEmission) maxEmission = emissionStrength;

          const prevSpeed = speedHoldRef.current.get(seg.edgeId) ?? 0;
          const speedHeld = Math.max(activity.speed, prevSpeed * speedDecay);
          speedHoldRef.current.set(seg.edgeId, speedHeld);
          const scrollSpeed = DYE_SCROLL_SPEED_MIN + speedHeld * (DYE_SCROLL_SPEED_MAX - DYE_SCROLL_SPEED_MIN);

          const edgeSeed = edgeHashSeedFor(seg.edgeId);
          const emitting = emissionStrength > DYE_EMISSION_EPSILON;
          // The shader's own plume half-width for this emission, plus the
          // guard band, in buffer pixels.
          const reachPx = (Math.max(emissionStrength * HALO_RADIUS_FLOW_UNITS, 1.5) + DYE_HALO_SLACK) * reachScale;

          for (let i = 0; i < segmentsInEdge; i++) {
            const p0 = seg.points[i];
            const p1 = seg.points[i + 1];
            setTexel(data, 0, segmentCount, p0.x, p0.y, p1.x, p1.y);
            setTexel(data, 1, segmentCount, activity.color[0], activity.color[1], activity.color[2], emissionStrength);
            setTexel(data, 2, segmentCount, scrollSpeed, edgeSeed, seg.cumulativeLengths[i], 0);
            if (emitting) {
              binner.add(
                segmentCount,
                (p0.x * zoom + panX) * scaleX,
                bufferHeight - (p0.y * zoom + panY) * scaleY,
                (p1.x * zoom + panX) * scaleX,
                bufferHeight - (p1.y * zoom + panY) * scaleY,
                reachPx,
                emissionStrength,
              );
            }
            segmentCount++;
          }
        }
        counters.segments = segmentCount;

        const { gl, program, uniforms, segmentTexture, headerTexture, listTexture, vertexBuffer } = glState;

        // Nothing can be visible when no segment survived the cap or every
        // one has decayed to the shader's own emission cutoff: the fragment
        // pass would output vec4(0) for every pixel. Clear the canvas once
        // and stop issuing draws until activity returns, so a stopped
        // project costs no GPU at all.
        if (segmentCount === 0 || maxEmission <= DYE_EMISSION_EPSILON) {
          if (!idleRef.current) {
            clearToBackground(gl);
            idleRef.current = true;
          }
          return;
        }
        idleRef.current = false;

        binner.finish();
        const bins = binner.stats;
        counters.draws++;
        counters.lastEntries = bins.entries;
        counters.lastNonEmptyTiles = bins.nonEmptyTiles;
        counters.lastMaxPerTile = bins.maxPerTile;
        counters.sumEntries += bins.entries;
        counters.sumNonEmptyTiles += bins.nonEmptyTiles;
        if (bins.maxPerTile > counters.maxPerTile) counters.maxPerTile = bins.maxPerTile;
        counters.overflow += bins.overflow;

        uploadSegmentData(gl, segmentTexture, data);
        uploadTileBins(gl, headerTexture, binner.tilesX, binner.tilesY, binner.header, listTexture, binner.listRows, binner.list);

        gl.useProgram(program);

        gl.activeTexture(gl.TEXTURE0);
        gl.bindTexture(gl.TEXTURE_2D, segmentTexture);
        gl.activeTexture(gl.TEXTURE1);
        gl.bindTexture(gl.TEXTURE_2D, headerTexture);
        gl.activeTexture(gl.TEXTURE2);
        gl.bindTexture(gl.TEXTURE_2D, listTexture);
        gl.uniform2f(uniforms.bufferSize, bufferWidth, bufferHeight);
        gl.uniform2f(uniforms.scale, scaleX, scaleY);
        gl.uniform2f(uniforms.pan, panX, panY);
        gl.uniform1f(uniforms.zoom, zoom);
        gl.uniform1f(uniforms.time, nowSeconds);

        gl.bindBuffer(gl.ARRAY_BUFFER, vertexBuffer);
        gl.enableVertexAttribArray(0);
        gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);

        // No clear needed: the fragment shader writes every pixel, opaque.
        gl.viewport(0, 0, gl.drawingBufferWidth, gl.drawingBufferHeight);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
      } catch (error) {
        stopped = true;
        console.warn("Signal Field: render loop failed, stopping", error);
      }
    };
    wake();

    return () => {
      stopped = true;
      wakeRef.current = () => {};
      window.clearTimeout(wakeTimer);
      cancelBeat(BEAT_FIELD, renderFrame);
      for (const unsubscribe of unsubscribers) unsubscribe();
      resizeObserver.disconnect();
      delete window.__loomSignalField;
      glState.gl.deleteProgram(glState.program);
      glState.gl.deleteBuffer(glState.vertexBuffer);
      glState.gl.deleteTexture(glState.segmentTexture);
      glState.gl.deleteTexture(glState.headerTexture);
      glState.gl.deleteTexture(glState.listTexture);
      glStateRef.current = null;
    };
    // Deliberately empty deps beyond mount: this effect owns the GL
    // context and the animation loop for the component's whole lifetime.
    // Everything the loop needs per-frame is read through refs (updated by
    // the other effects/hooks above) rather than through closures over
    // props/state that would otherwise force this to re-run.
  }, []);

  // The CSS background is the same colour the buffer clears to. It is what
  // shows when WebGL is unavailable or the context is lost, so the window
  // never goes transparent or black there. <Background> draws the dots above.
  // The wrapper stays put while holdViewWithCss moves the canvas during a pan,
  // so a strip the canvas uncovers shows the same empty-field colour rather
  // than React Flow's own, lighter pane background.
  return (
    <div
      style={{
        position: "absolute",
        inset: 0,
        zIndex: 0,
        pointerEvents: "none",
        overflow: "hidden",
        backgroundColor: FIELD_BACKGROUND_CSS,
      }}
    >
      <canvas
        ref={canvasRef}
        style={{
          position: "absolute",
          inset: 0,
          width: "100%",
          height: "100%",
          transformOrigin: "0 0",
          backgroundColor: FIELD_BACKGROUND_CSS,
        }}
      />
    </div>
  );
}
