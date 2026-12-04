// A small fixed per-track color palette for AudioLoop's multitrack
// arrangement — used by both the compact node's thumbnail
// (AudioLoopNode.tsx) and the big editor lane (AudioLoopEditor.tsx) so a
// clip's track reads at a glance in a multi-track arrangement, similar
// spirit to PORT_COLORS (portColors.ts) but indexed by track position
// rather than port kind. Cycles past 8 tracks — AudioLoop caps at 32
// (addAudioLoopTrack's own limit), well past the point distinct hues stay
// visually distinguishable anyway, so repeating is an acceptable trade-off.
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
