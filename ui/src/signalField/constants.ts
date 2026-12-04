/**
 * Shared tuning knobs and buffer sizes for the Signal Field background,
 * kept in one place since shader.ts (GLSL, via string interpolation),
 * glUtils.ts (texture sizing), and SignalField.tsx (segment-texture sizing)
 * all need the SAME numbers rather than three copies that could drift apart.
 */

// Generous for a hand-authored graph, same "bounded but roomy" precedent
// ModulationSnapshot::maxRoutes (64) already sets for this codebase — a
// segment here is one short line sampled from one edge's bezier curve
// (geometry.ts's BEZIER_SAMPLE_STEPS per edge), so this comfortably covers
// even a very large session's worth of wired edges. Raised from 1024 to
// 2048 when BEZIER_SAMPLE_STEPS went 6 -> 14 (finer chords, so the dye
// plume centres on the curve), keeping ~140 edges of headroom. The
// per-pixel shader loop breaks at the live segment count, so unused
// capacity is free; the data texture is only 2048 x 3 RGBA32F texels.
// Segments beyond this cap are simply dropped (see SignalField.tsx), same
// graceful-degradation precedent GraphModel::republishModulationRoutes
// already uses when ModulationSnapshot::maxRoutes is exceeded.
export const MAX_SEGMENTS = 2048;

// Row 0: (x0, y0, x1, y1) in flow space. Row 1: (r, g, b, emissionStrength).
// Row 2: (scrollSpeed, per-edge hash seed, cumulative arc length, unused) —
// see shader.ts's own layout comment.
export const SEGMENT_TEXTURE_ROWS = 3;

// Every cable is rendered as a soft fluid dye emitted from the wire:
// densest on the centerline, breaking into uneven lumps that ride ALONG the
// wire from the output end toward the input end — see shader.ts's
// dyeField() for the model. Two per-edge signal drivers shape it:
//   - SCROLL SPEED (row 2 x of the segment texture): how fast the lumps
//     travel along the wire. Driven by signal frequency — audio dominant
//     tone, MIDI note pitch, Control rate-of-change — low frequency crawls.
//   - EMISSION STRENGTH (row 1 alpha): drives BOTH the plume brightness and
//     its half-width, so a loud cable is a fat bright plume and a quiet one
//     shrinks toward a hairline (to nothing when idle). Driven by volume —
//     audio RMS, MIDI velocity, Control |value| — peak-held on the JS side
//     over DYE_TRAILING_TIME_CONSTANT_SECONDS.
// The dye color is fixed per kind: the wire's own port color, no
// signal-driven hue. A slow curl noise only adds organic wisp motion.

// PERF, in priority order: DYE_FBM_OCTAVES, then HALO_RADIUS_FLOW_UNITS,
// then FIELD_RESOLUTION_SCALE below.

// MAX plume half-width (flow-space units, so it scales with zoom). The live
// per-edge width is emission * this, so volume scales it down from here to
// zero.
export const HALO_RADIUS_FLOW_UNITS = 60.0;

// Guard band, in flow units, added to a segment's own reach when it is binned
// into screen tiles (tileBins.ts), so the falloff never hard-clips at a tile
// boundary.
export const DYE_HALO_SLACK = 8.0;

// Exponent on the distance falloff; higher = softer, more core-weighted.
export const DYE_EDGE_SOFTNESS = 2.2;

// Linear gain on the accumulated dye color before the shader's Reinhard
// tone-map (accumColor / (1 + accumColor)). >1 pushes the dye toward its
// full saturated color and lifts brightness; the Reinhard curve still
// stops a bright overlap of several edges from hard-clipping.
export const DYE_COLOR_GAIN = 2.4;

// How much of the plume brightness is fbm-modulated at the halo edge (the
// rest is an always-on baseline). Grows from 0 at the wire to this, so the
// plume is solid and continuous near the centerline and breaks into wisps
// toward the edge — no big dark gaps along the wire.
export const DYE_TEXTURE_DEPTH = 0.7;

// fbm spatial frequency for the cloud break-up. Higher = finer, more
// numerous wisps rather than a few big blobs.
export const DYE_NOISE_SCALE = 0.03;

// How fast the cloud pattern varies along the wire. Higher = more, smaller
// wisps down the wire's length. This pattern now SCROLLS along the wire
// (toward the input end) at the per-edge scroll speed below.
export const DYE_ALONG_WIRE_SCALE = 0.055;

// Along-wire scroll speed range, in flow units / second, mapped from the
// per-edge 0..1 frequency driver (min at lowest frequency, max at highest).
// Resolved on the JS side and written into the segment texture per edge.
export const DYE_SCROLL_SPEED_MIN = 4.0;
export const DYE_SCROLL_SPEED_MAX = 70.0;

// Peak-hold decay time constant for that 0..1 speed driver (JS side).
// Shorter than the emission hold: smooths Control's per-frame-delta jitter
// and lets a Control jab ripple briefly faster, then settle.
export const DYE_SPEED_TIME_CONSTANT_SECONDS = 0.35;

// Random lump sizes: amplitude (0..1) and along-wire spatial frequency of a
// slow noise that warps the along-wire sampling coordinate, locally
// compressing / stretching lump spacing so blobs vary in size. The warp
// rides with the scroll, so each lump keeps its size as it travels.
export const DYE_SIZE_JITTER = 0.65;
export const DYE_SIZE_JITTER_SCALE = 0.004;

// Outward wisp travel: speed (flow units / s the pattern moves away from
// the wire) and the pattern's spatial frequency in that outward axis.
export const DYE_OUTWARD_SPEED = 14.0;
export const DYE_OUTWARD_SCALE = 0.03;

// fbm octave count. PERF: the single biggest per-pixel cost knob.
export const DYE_FBM_OCTAVES = 4;

// Curl-noise scroll direction. Base angle in radians (flow space, +x right
// / +y down), how far it swings either side of that (radians), how fast
// that swing oscillates (rad/s). Since the lumps now travel along the wire,
// this only steers the curl noise that adds organic wisp motion.
export const DYE_WIND_BASE_ANGLE = -1.4;
export const DYE_WIND_WOBBLE = 0.5;
export const DYE_WIND_WOBBLE_SPEED = 0.06;

// How hard the cloud lookup is pulled back toward the wire along the
// OUTWARD NORMAL, per flow-unit of distance (dimensionless). This is what
// makes the fbm texture emanate radially from the centerline. 0 at the
// wire, grows outward.
export const DYE_RADIAL_SHEAR = 0.8;

// Curl displacement that grows the wisps, per flow-unit of distance.
export const DYE_SWIRL_SHEAR = 1.0;

// Curl noise spatial frequency.
export const DYE_SWIRL_SCALE = 0.006;

// Curl noise scroll speed (flow units / s).
export const DYE_SWIRL_SCROLL = 6.0;

// Emission peak-hold decay time constant (JS side, SignalField.tsx) — how
// long a burst stays visible after the signal itself drops.
export const DYE_TRAILING_TIME_CONSTANT_SECONDS = 0.6;

// Audio dye: shaping exponent on the linear-RMS -> emission-strength
// mapping (JS side, computeSegmentActivity's AUDIO branch only; MIDI and
// Control stay linear). <1 is a concave/compressive curve — it lifts quiet
// signals so a low-volume audio cable still shows visible dye, while a loud
// one stays near full strength. 1.0 restores the old linear response.
export const DYE_AUDIO_INTENSITY_EXPONENT = 0.45;

// Per-segment emission cutoff. The shader skips any segment at or below this
// (dyeField's `emission <= ...` test), so a segment this faint contributes
// exactly nothing to the output. The JS render loop reuses the SAME value:
// when every live segment's peak-held emission has decayed to this, the
// whole fragment pass is guaranteed to produce vec4(0), so SignalField.tsx
// clears the canvas once and stops issuing draws until activity returns —
// see its renderFrame idle check. One constant, not two copies that drift.
export const DYE_EMISSION_EPSILON = 0.001;

// Internal render resolution, in field-buffer pixels per CSS pixel. The field
// is a soft low-frequency glow, so it is drawn into a canvas whose backing
// store is this fraction of the CSS size and the compositor stretches it to
// fill the layer with bilinear filtering. Independent of devicePixelRatio on
// purpose: the cost of the fragment pass follows the buffer's pixel count, and
// on a high-DPI display a full-DPR buffer was 25x larger than this for no
// visible gain. Runtime-tunable through window.__loomSignalField.tune.
export const FIELD_RESOLUTION_SCALE = 0.5;

// Screen-space tile size in field-buffer pixels for the CPU segment binning
// (tileBins.ts). Each tile lists only the segments whose reach overlaps it, so
// a pixel's loop runs over a handful of segments instead of every live one.
export const FIELD_TILE_SIZE = 16;

// Most segments one tile may list. A tile that would exceed it keeps its
// strongest-emission segments and the rest are counted as overflow (see
// TileBinner). Stored in 8 bits of the tile header word, so < 256.
export const FIELD_TILE_CAP = 128;

// Capacity of the flat per-tile index list, in entries. The list texture is
// FIELD_LIST_WIDTH wide and FIELD_MAX_LIST_ENTRIES / FIELD_LIST_WIDTH rows
// tall; entries past it are dropped and counted as overflow.
export const FIELD_LIST_WIDTH = 1024;
export const FIELD_MAX_LIST_ENTRIES = 1 << 20;
