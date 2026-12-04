// Port and cable colors by signal type.
// Distinct from accent, crashed red and "Sandboxed" sky.
// Literal hex: the Signal Field reads them as numbers.
import type { PortKind } from "@/types";

export const PORT_COLORS: Record<PortKind, string> = {
  audio: "#22d3ee", // cyan
  midi: "#fbbf24", // amber
  control: "#c084fc", // purple, also every modulation mark
};
