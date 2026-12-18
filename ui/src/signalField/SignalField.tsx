/**
 * Ambient WebGL2 background: each live cable emits fluid dye.
 * Per-pixel model is dyeField() in shader.ts.
 * Peak-hold emission keeps short bursts visible for a moment.
 *
 * Geometry rebuilds only on node or edge changes.
 * Activity and view transform are read each rAF frame.
 *
 * Cost bounds: scaled-down buffer and per-tile segment bins.
 * The animation loop never triggers React renders.
 */
import { useCallback, useEffect, useMemo, useRef } from "react";
import { useReactFlow, useStoreApi, type InternalNode, type Handle, type Position } from "@xyflow/react";
import { useGraphStore, useNodesIgnoringPosition, type LoomNode, type LoomEdge } from "@/store";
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
  // Arc length from curve start to each point.
  // Keeps noise phase independent of chord length.
  cumulativeLengths: number[];
}

// Audio, MIDI and Control differ only in drivers.
// Scroll speed: dominant frequency, note pitch or rate of change.
// Width and brightness: RMS, velocity or absolute value.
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

// One edge's sampled curve, keyed by endpoint handles.
interface CachedEdgeSegments {
  sourceX: number;
  sourceY: number;
  sourcePosition: Position;
  targetX: number;
  targetY: number;
  targetPosition: Position;
  segments: EdgeSegments;
}

// Node drags change `nodes` on every pointer move.
// Only edges with moved endpoints are resampled.
// Returns a new cache holding live edges only.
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
  // Peak-held volume, velocity or |value|, 0..1.
  // Drives plume half-width and brightness.
  intensity: number;
  // Fixed dye color: the wire's own port color, every kind.
  color: Rgb;
  // 0..1 scroll speed driver.
  // Mapped to flow units/s in the render loop.
  speed: number;
}

// Per-edge noise seed, so overlapping plumes look different.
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
    // Control has no frequency, so use its rate of change.
    // The render loop peak-holds the delta against 30Hz sampling.
    const speed = clamp01(Math.abs(value - prevControlValue) * CONTROL_DELTA_SPEED_GAIN);
    return { intensity, color, speed };
  }

  // Exponent below 1 keeps quiet audio cables visible.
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
  // Recreated by applyBufferSize on grid size change.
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

// The canvas is opaque, which composites cheaper.
// It clears black on resize, so repaint the background.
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

// Meter data ticks at only 30Hz.
// Still views draw at 15fps, halving GPU cost.
// Measured GPU process 28% to 23% on 98 nodes.
// The slack avoids rAF jitter skipping a frame on 60Hz.
const MIN_RENDER_INTERVAL_MS = 1000 / 15 - 4;

// While panning or zooming, draw at about 30fps.
// Uncapped pans caused audio dropouts on a loaded project.
// holdViewWithCss keeps skipped frames aligned with the wires.
// Newly uncovered strips show the empty background until drawn.
const MOVING_RENDER_INTERVAL_MS = 1000 / 30 - 4;

// A still view draws only on beats other layers painted.
// Or after a publish, adding no composite frame.
// This fallback lets peak-hold decay finish and reach idle.
const UNSYNCED_FALLBACK_INTERVALS = 2;

// Channels computeSegmentActivity reads. Any change means draw.
const ACTIVITY_CHANNELS = ["edgeLevels", "edgeRmsLeft", "edgeMidiNotes", "edgeControlValues", "edgeDominantTone"] as const;

// Debug and harness surface: window.__loomSignalField.
// `last*` fields describe the most recent drawn frame.
interface FieldStats {
  // rAF callbacks past the throttle, and those drawn.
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
  const nodes = useNodesIgnoringPosition();
  const edges = useGraphStore((s) => s.edges);
  const enabled = useGraphStore((s) => s.signalFieldEnabled);
  const flow = useStoreApi();
  const { getInternalNode } = useReactFlow<LoomNode, LoomEdge>();

  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const glStateRef = useRef<GlState | null>(null);
  const enabledRef = useRef(enabled);
  // Set on resize or enable: draw immediately, unthrottled.
  const forceDrawRef = useRef(true);
  // CSS size, and the scaled field buffer size.
  const sizeRef = useRef({ cssWidth: 0, cssHeight: 0, bufferWidth: 0, bufferHeight: 0 });
  const edgeSegmentsRef = useRef<EdgeSegments[]>([]);
  const edgeSegmentCacheRef = useRef(new Map<number, CachedEdgeSegments>());
  const textureDataRef = useRef(new Float32Array(MAX_SEGMENTS * SEGMENT_TEXTURE_ROWS * 4));
  const binnerRef = useRef(new TileBinner());
  const startTimeRef = useRef(performance.now());
  const lastFrameSecondsRef = useRef(0);
  // Last frame that issued GL work, for the cap.
  const lastRenderMsRef = useRef(0);
  // Last frame's view. A change lifts the cap.
  const lastViewRef = useRef({ x: NaN, y: NaN, zoom: NaN });
  // True once idle and cleared. No draws until activity.
  const idleRef = useRef(false);
  // Peak-hold with decay per edge, 0..1.
  // Feeds emission strength, so short bursts linger.
  const emissionStrengthRef = useRef(new Map<number, number>());
  // Same for scroll speed, with a shorter time constant.
  // Smooths Control delta jitter at 30Hz.
  const speedHoldRef = useRef(new Map<number, number>());
  // Asks the render loop for a beat. A no-op until the loop's effect has run.
  const wakeRef = useRef<() => void>(() => {});
  // Last Control value per edge, for rate of change.
  const prevControlValueRef = useRef(new Map<number, number>());

  useEffect(() => {
    enabledRef.current = enabled;
    forceDrawRef.current = true;
    wakeRef.current();
  }, [enabled]);

  const nodesById = useMemo(() => new Map(nodes.map((n) => [n.data.id, n.data])), [nodes]);
  const buildInputRef = useRef({ edges, nodesById });
  buildInputRef.current = { edges, nodesById };

  const rebuildSegments = useCallback(() => {
    const input = buildInputRef.current;
    const built = buildEdgeSegments(input.edges, input.nodesById, getInternalNode, edgeSegmentCacheRef.current);
    edgeSegmentsRef.current = built.segments;
    edgeSegmentCacheRef.current = built.cache;
  }, [getInternalNode]);

  useEffect(rebuildSegments, [edges, nodesById, rebuildSegments]);

  // Node drags move internal nodes without re-rendering this component.
  useEffect(() => {
    let last = flow.getState().nodes;
    return flow.subscribe((state) => {
      if (state.nodes === last) return;
      last = state.nodes;
      rebuildSegments();
    });
  }, [flow, rebuildSegments]);

  // GL setup runs once. `enabled` only gates the render loop.
  //
  // Everything here is in try/catch on purpose.
  // Any exception escaping this effect hung the whole app.
  // selftest.ps1 reproduced the hang with a bare `throw`.
  // This layer is decorative: log, stay disabled, never throw.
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
    const glState = state; // `const` keeps the non-null type in closures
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

    // Sizes backing store and tile grid.
    // Resizing clears the canvas, so force the next draw.
    const applyBufferSize = () => {
      const size = sizeRef.current;
      if (size.cssWidth <= 0 || size.cssHeight <= 0) return;
      size.bufferWidth = Math.max(1, Math.round(size.cssWidth * settings.scale));
      size.bufferHeight = Math.max(1, Math.round(size.cssHeight * settings.scale));
      canvas.width = size.bufferWidth;
      canvas.height = size.bufferHeight;
      // Repaint now, or a black frame shows until redraw.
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

    // A GL error stops the loop and logs once.
    // Context loss must not throw 60 times a second.
    let stopped = false;
    // True after an activity publish since last draw.
    let published = false;
    // Request beats only with a reason to draw.
    // Constant requests would run paint lifecycle every frame.
    let wakeTimer = 0;
    // True while CSS holds an older view. A draw is owed.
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
    // Drawn at f*z0+p0, wanted at f*z+p.
    // So the canvas translates by `p - p0 * k`.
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
        // On disable, clear once so the last plume doesn't freeze.
        if (!idleRef.current) {
          clearToBackground(glState.gl);
          idleRef.current = true;
        }
        return;
      }

      const { cssWidth, cssHeight, bufferWidth, bufferHeight } = sizeRef.current;
      if (cssWidth <= 0 || cssHeight <= 0 || bufferWidth <= 0) return;

      // Read React Flow's store directly, never lagging a render.
      // Moving views use the looser cap plus CSS hold.
      // Still views also wait for a shared beat.
      const [panX, panY, zoom] = flow.getState().transform;
      const lastView = lastViewRef.current;
      const viewMoved = panX !== lastView.x || panY !== lastView.y || zoom !== lastView.zoom;
      const nowMs = performance.now();
      // Per beat, not per draw: stale publishes must not count.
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
      // Past here the canvas is redrawn or cleared.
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

        // Flow space to buffer pixels, y up like gl_FragCoord.
        // The shader inverts exactly this mapping.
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
          // Plume half-width plus guard band, in buffer pixels.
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

        // Nothing visible: clear once and stop drawing.
        // A stopped project then costs no GPU.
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
    // Empty deps: this effect owns GL context and loop.
    // Per-frame values come through refs.
  }, []);

  // CSS background matches the clear color.
  // It shows on WebGL failure, context loss, or pan strips.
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
