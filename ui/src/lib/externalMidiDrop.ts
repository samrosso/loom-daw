import * as bridge from "../bridge";

/**
 * MIDI dragged in from outside the app: an Explorer file, or a plugin
 * window that drags out its pattern as a .mid (Phoscyon and the like).
 * WebView2 hands these over as File objects with bytes but no disk path,
 * so the bytes are staged native-side (bridge.stageDroppedMidi) and the
 * resulting path goes through the same import calls as a Files-tab drop.
 */

/** True while an OS file drag is over the page. Payload is unreadable until drop. */
export function isExternalFileDrag(dt: DataTransfer | null): boolean {
  return !!dt && Array.from(dt.types).includes("Files");
}

/**
 * The first dropped file that looks like MIDI. A plugin's drag source can
 * name the file oddly or leave the MIME type empty, so a file with no
 * extension is still tried; the native side checks the "MThd" header.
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

/** Writes the file to a temp path native-side. Null if it isn't a MIDI file. */
export async function stageDroppedMidiFile(file: File): Promise<string | null> {
  const base64 = toBase64(await file.arrayBuffer());
  const path = await bridge.stageDroppedMidi(file.name, base64);
  return path || null;
}
