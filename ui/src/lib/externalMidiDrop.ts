import * as bridge from "../bridge";

/**
 * MIDI dragged from Explorer or a plugin window.
 * WebView2 gives bytes but no path.
 * So bytes are staged natively, then imported by path.
 */

/** Payload is unreadable until drop. */
export function isExternalFileDrag(dt: DataTransfer | null): boolean {
  return !!dt && Array.from(dt.types).includes("Files");
}

/**
 * Plugins may omit extension or MIME type.
 * So extensionless files pass. Native checks "MThd".
 */
export function findDroppedMidiFile(dt: DataTransfer | null): File | null {
  if (!dt) return null;
  const files = Array.from(dt.files);
  return (
    files.find((f) => /\.(mid|midi|smf)$/i.test(f.name) || f.type === "audio/midi" || f.type === "audio/x-midi") ??
    files.find((f) => !/\.[a-z0-9]{1,5}$/i.test(f.name)) ??
    null
  );
}

function toBase64(buffer: ArrayBuffer): string {
  const bytes = new Uint8Array(buffer);
  let binary = "";
  const chunk = 0x8000;
  for (let i = 0; i < bytes.length; i += chunk) {
    binary += String.fromCharCode(...bytes.subarray(i, i + chunk));
  }
  return btoa(binary);
}

/** Stages to a temp file. Null if not MIDI. */
export async function stageDroppedMidiFile(file: File): Promise<string | null> {
  const base64 = toBase64(await file.arrayBuffer());
  const path = await bridge.stageDroppedMidi(file.name, base64);
  return path || null;
}
