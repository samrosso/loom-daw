// Colors ports/handles and cables by signal type (audio/MIDI/control) — §6.2.
// Chosen to stay visually distinct from colors already meaningful elsewhere
// on a node: the accent = selected, red = crashed, sky = "Sandboxed" badge.
// The hex values are tokens.css's cyan-400, amber-400 and purple-400: the
// Signal Field reads them as numbers, so they stay literal here.
import type { PortKind } from "@/types";

export const PORT_COLORS: Record<PortKind, string> = {
  audio: "#22d3ee", // cyan
  midi: "#fbbf24", // amber
  control: "#c084fc", // purple, also every modulation mark
};
