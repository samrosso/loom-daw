/**
 * Frontend mirror of Source/Nodes/Analysis/AutoGainCompensation: the gain
 * in dB that brings a response curve's power, averaged equally per octave
 * over 20 Hz..20 kHz, back to unity, clamped to +-12 dB. FilterNode and
 * ParametricEqNode use it to draw the curve the node really outputs while
 * Auto Gain is on. Same probe layout as the backend; hand-synced, see
 * AGENTS.md's types.ts gotcha.
 */
const PROBE_COUNT = 256;
const MIN_HZ = 20;
const MAX_HZ = 20000;
export const MAX_AUTO_GAIN_DB = 12;

const PROBES_HZ: number[] = Array.from(
  { length: PROBE_COUNT },
  (_, i) => MIN_HZ * Math.pow(MAX_HZ / MIN_HZ, (i + 0.5) / PROBE_COUNT)
);

export function autoGainCompensationDb(responseDbAt: (hz: number) => number): number {
  let sum = 0;
  for (const hz of PROBES_HZ) sum += Math.pow(10, responseDbAt(hz) / 10);
  const mean = sum / PROBE_COUNT;
  if (mean === 1) return 0;
  const db = -10 * Math.log10(Math.max(1e-12, mean));
  return Math.max(-MAX_AUTO_GAIN_DB, Math.min(MAX_AUTO_GAIN_DB, db));
}
