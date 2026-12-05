// AudioLoop track colors by position. Cycles past 8.
const TRACK_PALETTE = [
  "#22d3ee", // cyan
  "#f472b6", // pink
  "#a3e635", // lime
  "#fb923c", // orange
  "#818cf8", // indigo
  "#facc15", // yellow
  "#34d399", // emerald
  "#f87171", // red
];

export function trackColor(trackIndex: number): string {
  return TRACK_PALETTE[trackIndex % TRACK_PALETTE.length];
}
