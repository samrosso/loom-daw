/**
 * Piano Roll note ids. A note's `id` is its identity for selection, drags
 * and undo, unique within one pattern (GraphTypes.h MidiNoteDescriptor).
 */
import type { MidiNoteDescriptor } from "@/types";

/**
 * Fills every missing or duplicate note id with a fresh one above the
 * list's maximum, in list order. The same rule as GraphTypes.h's
 * assignMissingNoteIds, so a list the backend fills and one filled here
 * agree. Returns the same array when nothing changed.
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

/** The next free note id in a list. */
export function nextNoteId(notes: MidiNoteDescriptor[]): number {
  let maxId = 0;
  for (const n of notes) if (n.id !== undefined && n.id > maxId) maxId = n.id;
  return maxId + 1;
}
