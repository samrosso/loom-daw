/**
 * Hand-rolled WebGL2 plumbing for the Signal Field.
 * One fullscreen pass needs no rendering library.
 */
import { FIELD_LIST_WIDTH, MAX_SEGMENTS, SEGMENT_TEXTURE_ROWS } from "@/signalField/constants";

export function compileShader(gl: WebGL2RenderingContext, type: number, source: string): WebGLShader {
  const shader = gl.createShader(type);
  if (!shader) throw new Error("Signal Field: gl.createShader returned null");

  gl.shaderSource(shader, source);
  gl.compileShader(shader);

  if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) {
    const info = gl.getShaderInfoLog(shader);
    gl.deleteShader(shader);
    throw new Error(`Signal Field: shader compile failed: ${info ?? "unknown error"}`);
  }

  return shader;
}

export function createProgram(
  gl: WebGL2RenderingContext,
  vertexSource: string,
  fragmentSource: string,
): WebGLProgram {
  const vertexShader = compileShader(gl, gl.VERTEX_SHADER, vertexSource);
  const fragmentShader = compileShader(gl, gl.FRAGMENT_SHADER, fragmentSource);

  const program = gl.createProgram();
  if (!program) throw new Error("Signal Field: gl.createProgram returned null");

  gl.attachShader(program, vertexShader);
  gl.attachShader(program, fragmentShader);
  gl.linkProgram(program);

  // The program holds references, so deleting is safe.
  gl.deleteShader(vertexShader);
  gl.deleteShader(fragmentShader);

  if (!gl.getProgramParameter(program, gl.LINK_STATUS)) {
    const info = gl.getProgramInfoLog(program);
    gl.deleteProgram(program);
    throw new Error(`Signal Field: program link failed: ${info ?? "unknown error"}`);
  }

  return program;
}

// One oversized triangle covering clip space.
const FULLSCREEN_TRIANGLE_VERTICES = new Float32Array([-1, -1, 3, -1, -1, 3]);

export function createFullscreenTriangleBuffer(gl: WebGL2RenderingContext): WebGLBuffer {
  const buffer = gl.createBuffer();
  if (!buffer) throw new Error("Signal Field: gl.createBuffer returned null");

  gl.bindBuffer(gl.ARRAY_BUFFER, buffer);
  gl.bufferData(gl.ARRAY_BUFFER, FULLSCREEN_TRIANGLE_VERTICES, gl.STATIC_DRAW);
  return buffer;
}

// RGBA32F: 8-bit would visibly quantize flow coordinates.
// NEAREST and CLAMP keep the texture complete on strict drivers.
export function createSegmentDataTexture(gl: WebGL2RenderingContext): WebGLTexture {
  const texture = gl.createTexture();
  if (!texture) throw new Error("Signal Field: gl.createTexture returned null");

  gl.bindTexture(gl.TEXTURE_2D, texture);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
  gl.texImage2D(
    gl.TEXTURE_2D,
    0,
    gl.RGBA32F,
    MAX_SEGMENTS,
    SEGMENT_TEXTURE_ROWS,
    0,
    gl.RGBA,
    gl.FLOAT,
    null,
  );

  return texture;
}

// `data` is exactly MAX_SEGMENTS * SEGMENT_TEXTURE_ROWS * 4 floats.
// Rows are stored one after another.
export function uploadSegmentData(gl: WebGL2RenderingContext, texture: WebGLTexture, data: Float32Array): void {
  gl.bindTexture(gl.TEXTURE_2D, texture);
  gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, MAX_SEGMENTS, SEGMENT_TEXTURE_ROWS, gl.RGBA, gl.FLOAT, data);
}

// Integer textures for tile bins. They cannot be filtered.
// NEAREST is mandatory. Read with texelFetch only.
export function createIntegerTexture(gl: WebGL2RenderingContext, internalFormat: number, width: number, height: number): WebGLTexture {
  const texture = gl.createTexture();
  if (!texture) throw new Error("Signal Field: gl.createTexture returned null");

  const type = internalFormat === gl.R16UI ? gl.UNSIGNED_SHORT : gl.UNSIGNED_INT;
  gl.bindTexture(gl.TEXTURE_2D, texture);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
  gl.texImage2D(gl.TEXTURE_2D, 0, internalFormat, width, height, 0, gl.RED_INTEGER, type, null);
  return texture;
}

// `listRows` is 0 on frames with no live segment.
export function uploadTileBins(
  gl: WebGL2RenderingContext,
  headerTexture: WebGLTexture,
  tilesX: number,
  tilesY: number,
  header: Uint32Array,
  listTexture: WebGLTexture,
  listRows: number,
  list: Uint16Array,
): void {
  gl.bindTexture(gl.TEXTURE_2D, headerTexture);
  gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, tilesX, tilesY, gl.RED_INTEGER, gl.UNSIGNED_INT, header);
  if (listRows > 0) {
    gl.bindTexture(gl.TEXTURE_2D, listTexture);
    gl.texSubImage2D(
      gl.TEXTURE_2D,
      0,
      0,
      0,
      FIELD_LIST_WIDTH,
      listRows,
      gl.RED_INTEGER,
      gl.UNSIGNED_SHORT,
      list,
    );
  }
}
