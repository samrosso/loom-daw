/**
 * GLSL source for the Signal Field background — one full-canvas
 * fragment pass rendering every live cable as a soft fluid dye emitted
 * from the wire: color densest on the centerline, radiating out along the
 * wire's own normal, breaking into uneven lumps that ride ALONG the wire
 * from the output end toward the input end. Per-edge scroll speed (how fast
 * the lumps travel) comes from the signal's frequency; per-edge emission
 * (row 1 alpha) drives both the brightness and the plume half-width, so a
 * quiet cable shrinks to a hairline. Color is fixed per kind — the wire's
 * own port color. A slow curl noise only adds organic wisp motion. See
 * this feature's design doc (the plan this was built from) for the overall
 * concept; this file is just the shader math.
 *
 * Segment data (one row-triple per edge-curve-sample, up to MAX_SEGMENTS)
 * comes in via a data texture rather than a uniform array — WebGL2 only
 * guarantees 256 vec4 fragment uniforms by spec minimum, nowhere near
 * enough for a large graph's worth of edges, while a texture has no such
 * practical ceiling.
 *
 * A pixel does not loop over every segment. SignalField.tsx bins the
 * segments into FIELD_TILE_SIZE-pixel screen tiles each frame (tileBins.ts)
 * and uploads two integer textures; main() reads its tile's header and loops
 * over that tile's segment indices only, skipping empty tiles outright.
 */
import {
  DYE_ALONG_WIRE_SCALE,
  DYE_COLOR_GAIN,
  DYE_EDGE_SOFTNESS,
  DYE_EMISSION_EPSILON,
  DYE_FBM_OCTAVES,
  DYE_NOISE_SCALE,
  DYE_OUTWARD_SCALE,
  DYE_OUTWARD_SPEED,
  DYE_RADIAL_SHEAR,
  DYE_SIZE_JITTER,
  DYE_SIZE_JITTER_SCALE,
  DYE_SWIRL_SCALE,
  DYE_SWIRL_SCROLL,
  DYE_SWIRL_SHEAR,
  DYE_TEXTURE_DEPTH,
  DYE_WIND_BASE_ANGLE,
  DYE_WIND_WOBBLE,
  DYE_WIND_WOBBLE_SPEED,
  FIELD_LIST_WIDTH,
  FIELD_TILE_CAP,
  FIELD_TILE_SIZE,
  HALO_RADIUS_FLOW_UNITS,
} from "@/signalField/constants";

// GLSL ES 3.00 float literals must carry a decimal point or exponent - a
// bare `26` is an int literal, not a float one. JS's default number-to-
// string stringifies a whole number like 26.0 as "26", so interpolating
// one of this file's constants directly into the shader source below can
// silently produce an int literal where a float is expected. Routing every
// numeric constant through this first avoids relying on GLSL's implicit
// int->float conversion rules holding in every expression they end up in
// (including as arguments to a built-in like smoothstep(), where overload
// resolution is stricter than plain arithmetic).
function glslFloat(n: number): string {
  return Number.isInteger(n) ? `${n}.0` : `${n}`;
}

// The app's canvas background (the colour <Background> used to paint under a
// transparent field). The field canvas is opaque, so it owns this colour: the
// shader composites the dye over it, and SignalField.tsx clears to it.
export const FIELD_BACKGROUND = 10 / 255;

export const VERTEX_SHADER_SOURCE = `#version 300 es
// A single oversized triangle covering the whole clip-space viewport -
// cheaper than a two-triangle quad, and no fragment work is wasted since
// the fragment shader only ever reads gl_FragCoord, never a UV varying.
layout(location = 0) in vec2 aPosition;
void main() {
  gl_Position = vec4(aPosition, 0.0, 1.0);
}
`;

export const FRAGMENT_SHADER_SOURCE = `#version 300 es
precision highp float;

precision highp int;
precision highp usampler2D;

#define TILE_SIZE ${FIELD_TILE_SIZE}
#define TILE_CAP ${FIELD_TILE_CAP}
#define LIST_WIDTH_BITS ${Math.log2(FIELD_LIST_WIDTH)}u

// Segment layout, one column per segment, three rows (see SignalField.tsx's
// buildSegmentTextureData): row 0 = (x0, y0, x1, y1) in flow space; row 1 =
// (r, g, b, emissionStrength - the per-segment strength every plume
// contribution is multiplied by, and also the per-edge plume half-width
// fraction); row 2 = (scrollSpeed in flow units/s toward the input end,
// per-edge hash seed, cumulative arc length from the edge's own start to
// this segment's start point, unused).
uniform sampler2D uSegmentData;

// Tile bins (tileBins.ts). uTileHeader: one uint per tile, (offset << 8) |
// count, indexed by the tile's bottom-up grid coordinate like gl_FragCoord.
// uTileList: the flat segment indices, LIST_WIDTH per row, ascending within
// a tile.
uniform usampler2D uTileHeader;
uniform usampler2D uTileList;

// Field-buffer size in pixels, and buffer pixels per CSS pixel on each axis,
// needed to turn gl_FragCoord (buffer pixels, bottom-left origin) into the
// same CSS-pixel, top-left-origin space React Flow's own uPan/uZoom are
// expressed in. The scale is per axis because the buffer size is rounded.
uniform vec2 uBufferSize;
uniform vec2 uScale;
uniform vec2 uPan;
uniform float uZoom;

uniform float uTime;

out vec4 fragColor;

float distanceToSegment(vec2 p, vec2 a, vec2 b, out float tAlong, out vec2 proj) {
  vec2 ab = b - a;
  float lenSq = max(dot(ab, ab), 1e-6);
  float t = clamp(dot(p - a, ab) / lenSq, 0.0, 1.0);
  proj = a + ab * t;
  tAlong = t * length(ab);
  return distance(p, proj);
}

// Cheap hash (no texture lookup) - good enough to break up the dye cloud
// and de-correlate two edges, not meant to be a high-quality PRNG.
float hash12(vec2 p) {
  vec3 p3 = fract(vec3(p.xyx) * 0.1031);
  p3 += dot(p3, p3.yzx + 33.33);
  return fract((p3.x + p3.y) * p3.z);
}

// Smoothed value noise from hash12 (no texture lookup).
float valueNoise(vec2 p) {
  vec2 i = floor(p);
  vec2 f = fract(p);
  vec2 u = f * f * (3.0 - 2.0 * f);
  float a = hash12(i + vec2(0.0, 0.0));
  float b = hash12(i + vec2(1.0, 0.0));
  float c = hash12(i + vec2(0.0, 1.0));
  float d = hash12(i + vec2(1.0, 1.0));
  return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// DYE_FBM_OCTAVES octaves of value noise, remapped to [0, 1]. The
// per-segment cloud break-up.
float fbm(vec2 p) {
  float sum = 0.0;
  float amp = 0.5;
  float norm = 0.0;
  vec2 q = p;
  for (int o = 0; o < ${DYE_FBM_OCTAVES}; o++) {
    sum += amp * valueNoise(q);
    norm += amp;
    q *= 2.02;
    amp *= 0.5;
  }
  return sum / max(norm, 1e-6);
}

// Cheap 2-octave fbm, just for the curl gradient below.
float fbm2(vec2 p) {
  return 0.66667 * valueNoise(p) + 0.33333 * valueNoise(p * 2.02);
}

// 90-deg-rotated finite-difference gradient of a 2-octave fbm, ~unit length.
vec2 curlNoise(vec2 p) {
  const float e = 1.0;
  float nx1 = fbm2(p + vec2(e, 0.0));
  float nx2 = fbm2(p - vec2(e, 0.0));
  float ny1 = fbm2(p + vec2(0.0, e));
  float ny2 = fbm2(p - vec2(0.0, e));
  vec2 grad = vec2(nx1 - nx2, ny1 - ny2) / (2.0 * e);
  return normalize(vec2(grad.y, -grad.x) + vec2(1e-5));
}

// The whole field for one pixel. Emission is RADIAL: the dye radiates
// outward along each wire's own normal, so it comes off the cable the same
// way regardless of orientation. The cloud lookup is pulled back toward the
// wire along that outward normal, so the fbm texture emanates from the
// centerline. The along-wire noise coordinate SCROLLS toward the input end
// at the per-edge scroll speed, carrying the lumps down the wire; a slow
// along-wire warp gives them random sizes. The plume half-width is the
// per-edge emission, so volume sets how far the dye reaches. Curl noise
// only adds organic wisp motion.
// Single-pass, no framebuffer feedback, nothing integrated over time.
vec4 dyeField(vec2 pixelFlow, uint listOffset, uint listCount) {
  // Slowly-wobbling direction, used ONLY to scroll the curl noise so the
  // turbulence animates; it does not transport the dye.
  float windAngle = ${glslFloat(DYE_WIND_BASE_ANGLE)}
                  + sin(uTime * ${glslFloat(DYE_WIND_WOBBLE_SPEED)}) * ${glslFloat(DYE_WIND_WOBBLE)};
  vec2 windDir = vec2(cos(windAngle), sin(windAngle));

  // Curl field sampled at this pixel, scrolling with the wind so the
  // turbulence animates.
  vec2 curl = curlNoise(pixelFlow * ${glslFloat(DYE_SWIRL_SCALE)}
                        + windDir * uTime * ${glslFloat(DYE_SWIRL_SCROLL)});

  vec3 accumColor = vec3(0.0);
  float accumWeight = 0.0;

  // Per-edge accumulation. An edge's chord segments are contiguous in
  // uSegmentData and share one edgeSeed (motionData.y). Summing every
  // segment that comes near a pixel double-counts at each internal chord
  // vertex - that beads a long wire into a row of bright "balls" and makes
  // its middle brighter than its ends. Instead keep only the STRONGEST
  // segment per edge and add it once, so an edge is a single smooth plume;
  // different edges still blend additively.
  float edgeSeed = -1.0;
  vec3 edgeColor = vec3(0.0);
  float edgeBest = 0.0;

  for (int k = 0; k < TILE_CAP; k++) {
    if (uint(k) >= listCount) break;

    uint listIndex = listOffset + uint(k);
    int i = int(texelFetch(uTileList, ivec2(int(listIndex & ${FIELD_LIST_WIDTH - 1}u), int(listIndex >> LIST_WIDTH_BITS)), 0).r);

    vec4 posData = texelFetch(uSegmentData, ivec2(i, 0), 0);
    vec4 colorData = texelFetch(uSegmentData, ivec2(i, 1), 0);
    vec4 motionData = texelFetch(uSegmentData, ivec2(i, 2), 0);

    // Flush the previous edge when the seed changes (seeds are bit-exact
    // across an edge's segments - see SignalField.tsx's edgeHashSeedFor).
    if (motionData.y != edgeSeed) {
      accumColor += edgeColor;
      accumWeight += edgeBest;
      edgeSeed = motionData.y;
      edgeColor = vec3(0.0);
      edgeBest = 0.0;
    }

    float emission = colorData.a;   // per-segment emission strength
    if (emission <= ${glslFloat(DYE_EMISSION_EPSILON)}) continue;

    // Per-edge plume half-width: emission (peak-held volume / velocity /
    // |value|) scales it down from HALO_RADIUS to nothing on a quiet cable.
    // A small floor keeps the thinnest plume from aliasing into a hard
    // hairline. SignalField.tsx bins this segment into a tile using the same
    // reach (plus a guard band), so the tile list already excludes most
    // segments that are too far away.
    float reach = max(emission * ${glslFloat(HALO_RADIUS_FLOW_UNITS)}, 1.5);

    // Distance to the REAL wire - the plume core does not translate off it.
    float tAlongLocal;
    vec2 onWire;
    float d = distanceToSegment(pixelFlow, posData.xy, posData.zw, tAlongLocal, onWire);
    // At or past the reach the falloff below is exactly 0, so the segment
    // contributes nothing and cannot become the edge's strongest.
    if (d >= reach) continue;

    // Outward unit normal at this pixel (radial direction away from the
    // wire). Continuous into the cloud lookup below since radial * d -> 0.
    vec2 radial = (pixelFlow - onWire) / max(d, 0.001);

    // 1 at the wire, 0 at the reach distance. smoothstep needs
    // edge0 < edge1, so this is 1 - smoothstep(0, reach, d), not
    // smoothstep(reach, 0, d).
    float falloff = pow(1.0 - smoothstep(0.0, reach, d), ${glslFloat(DYE_EDGE_SOFTNESS)});

    // Pull the cloud lookup back toward the wire along the OUTWARD NORMAL
    // (so the texture emanates radially from the centerline), then curl it.
    // Both scaled by distance, so the effect is 0 on the wire and grows out.
    vec2 cloudPos = pixelFlow
                  - radial * d * ${glslFloat(DYE_RADIAL_SHEAR)}
                  - curl   * d * ${glslFloat(DYE_SWIRL_SHEAR)};

    float scrollSpeed = motionData.x;                 // flow units / s, output -> input
    float arcPhase = motionData.z + tAlongLocal;      // cumulative arc length, grows source -> target
    float scrolled = arcPhase - uTime * scrollSpeed;  // lumps ride toward the input end

    // Random lump sizes: a slow low-frequency noise along the wire warps
    // the along-wire sampling coordinate, locally compressing / stretching
    // the lump spacing so blobs vary in size instead of an even bead
    // spacing. The warp rides with the scroll, so a given lump keeps its
    // size as it travels.
    float sizeWarp = ${glslFloat(DYE_SIZE_JITTER)}
                   * (fbm2(vec2(scrolled * ${glslFloat(DYE_SIZE_JITTER_SCALE)}, motionData.y)) - 0.5);

    // Outward-scrolling phase: as time advances a given distance-from-wire
    // samples an earlier pattern, so the wisps appear to travel outward.
    float outwardPhase = (d - uTime * ${glslFloat(DYE_OUTWARD_SPEED)}) * ${glslFloat(DYE_OUTWARD_SCALE)};

    float n = fbm(cloudPos * ${glslFloat(DYE_NOISE_SCALE)}
                  + vec2(scrolled * ${glslFloat(DYE_ALONG_WIRE_SCALE)} + sizeWarp, outwardPhase)
                  + motionData.y);   // motionData.y == edgeSeed

    // Only part of the brightness is fbm-modulated, and that part grows
    // with distance across the (volume-scaled) plume: solid and continuous
    // near the centerline, breaking into wisps toward the edge.
    float td = ${glslFloat(DYE_TEXTURE_DEPTH)} * smoothstep(0.0, reach, d);
    float cloud = mix(1.0 - td, 1.0, n);

    float contribution = falloff * cloud * emission;
    if (contribution > edgeBest) {
      edgeBest = contribution;
      edgeColor = contribution * colorData.rgb;
    }
  }
  // Flush the final edge.
  accumColor += edgeColor;
  accumWeight += edgeBest;

  vec3 boosted = accumColor * ${glslFloat(DYE_COLOR_GAIN)};
  vec3 mapped = boosted / (1.0 + boosted);          // Reinhard, kept
  float alpha = clamp(accumWeight, 0.0, 1.0);
  return vec4(mapped * alpha, alpha);              // premultiplied
}

// The canvas is opaque, so the dye is blended over the background here, the
// same premultiplied "over" the browser used to do when compositing.
const vec3 BACKGROUND = vec3(${glslFloat(FIELD_BACKGROUND)});

void main() {
  // Whole-tile reject first: a tile no segment's reach overlaps gets no dye,
  // so skip the curl noise and the loop for it. That is most of the canvas.
  uint header = texelFetch(uTileHeader, ivec2(gl_FragCoord.xy) / TILE_SIZE, 0).r;
  uint listCount = header & 255u;
  if (listCount == 0u) {
    fragColor = vec4(BACKGROUND, 1.0);
    return;
  }

  vec2 cssPixel = vec2(gl_FragCoord.x, uBufferSize.y - gl_FragCoord.y) / uScale;
  vec2 pixelFlow = (cssPixel - uPan) / uZoom;

  vec4 dye = dyeField(pixelFlow, header >> 8u, listCount);
  fragColor = vec4(dye.rgb + BACKGROUND * (1.0 - dye.a), 1.0);
}
`;
