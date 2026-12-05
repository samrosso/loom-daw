/**
 * Note ids drive selection, drags and undo.
 * Unique per pattern, see MidiNoteDescriptor.
 */
import type { MidiNoteDescriptor } from "@/types";

/**
 * Fills missing or duplicate ids above the maximum.
 * Matches assignMissingNoteIds in GraphTypes.h.
 * Returns the same array if unchanged.
 */
export function withNoteIds(notes: MidiNoteDescriptor[]): MidiNoteDescriptor[] {
  let maxId = 0;
  for (const n of notes) if (n.id !== undefined && n.id > maxId) maxId = n.id;
  const seen = new Set<number>();
  let out: MidiNoteDescriptor[] | null = null;
  notes.forEach((n, i) => {
    let id = n.id ?? 0;
    if (id <= 0 || seen.has(id)) {
      id = ++maxId;
      out ??= notes.slice();
      out[i] = { ...n, id };
    }
    seen.add(id);
  });
  return out ?? notes;
}

/** Next free id. */
export function nextNoteId(notes: MidiNoteDescriptor[]): number {
  let maxId = 0;
  for (const n of notes) if (n.id !== undefined && n.id > maxId) maxId = n.id;
  return maxId + 1;
}
