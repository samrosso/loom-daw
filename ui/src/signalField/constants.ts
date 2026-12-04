/**
 * Signal Field tuning knobs and buffer sizes.
 * Shared so shader, textures and CPU code cannot drift.
 */

// One segment is one sampled chord of an edge.
// Unused capacity is free: the shader stops at live count.
// Segments past this cap are dropped.
export const MAX_SEGMENTS = 2048;

// Row 0: x0, y0, x1, y1 in flow space.
// Row 1: r, g, b, emissionStrength.
// Row 2: scrollSpeed, hash seed, arc length, unused.
export const SEGMENT_TEXTURE_ROWS = 3;

// Dye is densest at the wire. Lumps travel toward inputs.
// Scroll speed follows frequency, pitch or rate of change.
// Emission drives brightness and width: RMS, velocity or value.
// Color is the wire's port color.

// PERF, in priority order: DYE_FBM_OCTAVES, then HALO_RADIUS_FLOW_UNITS,
// then FIELD_RESOLUTION_SCALE below.

// Max plume half-width in flow units, scaled by emission.
export const HALO_RADIUS_FLOW_UNITS = 60.0;

// Binning guard band, so falloff never clips at tiles.
export const DYE_HALO_SLACK = 8.0;

// Exponent on the distance falloff; higher = softer, more core-weighted.
export const DYE_EDGE_SOFTNESS = 2.2;

// Gain before the Reinhard tone-map, which prevents clipping.
export const DYE_COLOR_GAIN = 2.4;

// Share of brightness that fbm modulates at the edge.
// Zero at the wire, so the centerline stays continuous.
export const DYE_TEXTURE_DEPTH = 0.7;

// Cloud fbm frequency. Higher means finer wisps.
export const DYE_NOISE_SCALE = 0.03;

// Along-wire variation. Higher means more, smaller wisps.
export const DYE_ALONG_WIRE_SCALE = 0.055;

// Scroll speed range in flow units per second.
export const DYE_SCROLL_SPEED_MIN = 4.0;
export const DYE_SCROLL_SPEED_MAX = 70.0;

// Speed peak-hold decay. Shorter than the emission hold.
export const DYE_SPEED_TIME_CONSTANT_SECONDS = 0.35;

// Lump size variation: amplitude and along-wire frequency.
// The warp scrolls too, so lumps keep their size.
export const DYE_SIZE_JITTER = 0.65;
export const DYE_SIZE_JITTER_SCALE = 0.004;

// Outward wisp speed and spatial frequency.
export const DYE_OUTWARD_SPEED = 14.0;
export const DYE_OUTWARD_SCALE = 0.03;

// fbm octave count. PERF: the single biggest per-pixel cost knob.
export const DYE_FBM_OCTAVES = 4;

// Curl noise direction: base angle, swing, swing rate.
// Radians, in flow space with +y down.
export const DYE_WIND_BASE_ANGLE = -1.4;
export const DYE_WIND_WOBBLE = 0.5;
export const DYE_WIND_WOBBLE_SPEED = 0.06;

// Pulls the noise lookup toward the wire, per flow unit.
// Makes wisps emanate radially from the centerline.
export const DYE_RADIAL_SHEAR = 0.8;

// Curl displacement that grows the wisps, per flow-unit of distance.
export const DYE_SWIRL_SHEAR = 1.0;

// Curl noise spatial frequency.
export const DYE_SWIRL_SCALE = 0.006;

// Curl noise scroll speed, flow units per second.
export const DYE_SWIRL_SCROLL = 6.0;

// Emission peak-hold decay: how long bursts stay visible.
export const DYE_TRAILING_TIME_CONSTANT_SECONDS = 0.6;

// Audio only. Below 1 lifts quiet signals into view.
export const DYE_AUDIO_INTENSITY_EXPONENT = 0.45;

// The shader skips segments at or below this emission.
// The render loop uses it to detect idle.
export const DYE_EMISSION_EPSILON = 0.001;

// Field buffer pixels per CSS pixel, ignoring devicePixelRatio.
// Full DPR cost 25x more for no visible gain.
// Tunable via window.__loomSignalField.tune.
export const FIELD_RESOLUTION_SCALE = 0.5;

// Tile size in buffer pixels for CPU segment binning.
export const FIELD_TILE_SIZE = 16;

// Excess segments per tile are dropped, weakest first.
// Stored in 8 bits, so below 256.
export const FIELD_TILE_CAP = 128;

// Index list capacity. Overflow entries are dropped and counted.
export const FIELD_LIST_WIDTH = 1024;
export const FIELD_MAX_LIST_ENTRIES = 1 << 20;
