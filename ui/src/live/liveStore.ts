/**
 * Keyed store for the ~30Hz push data. Outside zustand on purpose:
 * each set() there runs every selector in the app.
 * A publish wakes only listeners of changed keys.
 * Framework-free. React bindings are in useLive.ts.
 *
 * publish() takes ownership of its object. Never mutate it after.
 * Change detection is Object.is per key.
 * Object values compare one level deep, keeping old references.
 * A key missing from the new snapshot counts as changed.
 */
import type { ChordLiveState } from "@/types";

export interface SwitchLiveState {
  activeInput: number;
  pendingInput: number;
  // Sequence mode only: a manual pick has the node off its sequence.
  live: boolean;
}

// One Arpeggiator's step strip, minus nodeId.
export interface ArpeggiatorLiveState {
  pitches: number[];
  step: number;
  octave: number;
}

// One Granular node's grain display, minus nodeId.
export interface GranularLiveState {
  grains: number[];
  live: boolean;
  livePeaks: number[] | null;
}

// One Pitch Tracker tick, minus nodeId.
// `pitches` and `notes` hold only new hops. The node keeps history.
export interface PitchTrackerLiveState {
  note: number;
  confidence: number;
  level: number;
  sounding: number;
  fps: number;
  seq: number;
  pitches: number[];
  notes: number[];
}

// One Envelope Follower tick, minus nodeId.
// `input` and `output` hold only new hops. The node keeps history.
export interface EnvelopeFollowerLiveState {
  fps: number;
  seq: number;
  input: number[];
  output: number[];
}

// One Stereo Utility tick, minus nodeId.
export interface StereoUtilityLiveState {
  correlation: number;
  width: number;
  gonioX: number[];
  gonioY: number[];
}

// One Saturation node's meters, minus nodeId.
// A Noise node's scope window, see types.ts's NoiseScopeUpdateEvent.
export interface NoiseScopeLive {
  position: number;
  first: number;
  samplesPerCycle: number;
  pastOnly: boolean;
  values: number[];
  valuesB: number[];
  gates: number[];
  loopStarts: number[];
}

export interface SaturationLiveState {
  inputPeak: number;
  outputPeak: number;
  shaperPeak: number;
  autoGainDb: number;
  latencySamples: number;
  latencyMs: number;
}

export interface FilterSpectrumLive {
  input: number[];
  output: number[];
}

export interface MeterNodeLiveState {
  peakLeft: number;
  peakRight: number;
  rmsLeft: number;
  rmsRight: number;
  truePeakLeft: number;
  truePeakRight: number;
  truePeakMax: number;
  levelLeft: number;
  levelRight: number;
  clipCount: number;
  lufsMomentary: number;
  lufsShortTerm: number;
  lufsIntegrated: number;
  loudnessRange: number;
  correlation: number;
  width: number;
  bands?: number[];
  bandsSide?: number[];
  scopeMin?: number[];
  scopeMax?: number[];
  gonioX?: number[];
  gonioY?: number[];
}

export interface RecorderLiveState {
  armed: boolean;
  recording: boolean;
  elapsedSeconds: number;
  peakLevel: number;
  rmsLevel: number;
  waveformBucketCount: number;
  waveformGeneration: number;
  waitingForBar: boolean;
}

// See HardwareInputStateUpdateEvent.
export interface HardwareInputLiveState {
  peakLevel: number;
  rmsLevel: number;
  sourcePresent: boolean;
}

// Bit N = input pair N+1. See MixerRecordStateUpdateEvent.
export interface MixerRecordLiveState {
  recordingMask: number;
  waitingForBarMask: number;
  muteWaitingMask: number;
}

// Looper node transport readout, see LooperState in NodeStateSnapshot.h.
// `state`: 0 empty, 1 waiting, 2 recording. 3 playing,
// 4 overdubbing. 5 stopped.
export interface LooperLiveState {
  state: number;
  position: number;
  lengthSeconds: number;
  lengthBeats: number;
  canUndo: boolean;
  canRedo: boolean;
  synced: boolean;
  stopPending: boolean;
  // A fixed length Sync take's target. 0 otherwise.
  targetBeats: number;
}

export interface MidiRecorderLiveState {
  armed: boolean;
  recording: boolean;
  elapsedSeconds: number;
  capturedEventCount: number;
  overflowed: boolean;
}

export interface ResamplerLiveState {
  armed: boolean;
  capturing: boolean;
  elapsedBeats: number;
  limitBeats: number;
  peakLevel: number;
  rmsLevel: number;
  overran: boolean;
  waveformBucketCount: number;
  waveformGeneration: number;
  waveformBucketsPerSegment: number;
  sectionCount: number;
  selectedSection: number;
  playbackPosition: number;
}

// See SamplePreviewUpdateEvent.
export interface SamplePreviewLiveState {
  path: string;
  playing: boolean;
  seconds: number;
}

/**
 * A capture's min/max peak buckets, built from pulled waveform deltas.
 * Not a tick payload: it changes only while capturing.
 */
export interface LiveWaveform {
  minPeaks: number[];
  maxPeaks: number[];
  generation: number;
}

/**
 * One open automation take, accumulated from the recording push.
 * A take with nothing new keeps its object, waking nobody.
 */
export interface LiveRecordingTake {
  id: number;
  kind: "automation" | "switch";
  start: number;
  provisional: boolean;
  points: readonly (readonly [number, number])[];   // [beats, fraction]
  changes: readonly (readonly [number, number])[];  // [beats, port]
}

/**
 * A Drum Kit's readout, 16 entries each: a hit counter,
 * A Drum Kit readout, 16 entries each. Hit counter,
 * last velocity 0..1. Playback fraction or -1.
 */
export interface DrumKitPadsLive {
  triggers: number[];
  velocities: number[];
  positions: number[];
}

// One MIDI Transpose or Velocity tick, minus nodeId.
// `events`: new Note Ons only, four numbers each.
export interface MidiNoteActivityLive {
  seq: number;
  events: number[];
}

export type TransportKey = "ppqPosition" | "elapsedSeconds";

/** Channel name -> the type of its keys and values. */
export interface LiveChannelMap {
  // Per-edge, keyed by edge id.
  edgeLevels: { key: number; value: number };
  edgeRmsLevels: { key: number; value: number };
  edgeRmsLeft: { key: number; value: number };
  edgeRmsRight: { key: number; value: number };
  edgeMidiNotes: { key: number; value: number };
  edgeControlValues: { key: number; value: number };
  edgeDominantTone: { key: number; value: number };
  edgePeakLeft: { key: number; value: number };
  edgePeakRight: { key: number; value: number };
  edgeTruePeakLeft: { key: number; value: number };
  edgeTruePeakRight: { key: number; value: number };
  edgeClipCounts: { key: number; value: number };
  // Keyed by `${nodeId}:${paramId}`.
  modulatedValues: { key: string; value: number };
  // Per-node, keyed by node id.
  lfoPhases: { key: number; value: number };
  envelopePhases: { key: number; value: number };
  curveLfoPhases: { key: number; value: number };
  noiseScopes: { key: number; value: NoiseScopeLive };
  midiSwitchState: { key: number; value: SwitchLiveState };
  audioSwitchState: { key: number; value: SwitchLiveState };
  samplerPlayback: { key: number; value: number };
  audioLoopPlayback: { key: number; value: number };
  sequencerAnchors: { key: number; value: number };
  // The Sequencer's current step after Direction, -1 when idle.
  sequencerSteps: { key: number; value: number };
  drumKitPads: { key: number; value: DrumKitPadsLive };
  compressorGainReduction: { key: number; value: number };
  saturationStates: { key: number; value: SaturationLiveState };
  // The backend-computed transfer curve, 128 outputs for inputs -1..+1.
  saturationCurves: { key: number; value: number[] };
  filterSpectra: { key: number; value: FilterSpectrumLive };
  // Parametric EQ post-EQ spectrum bands, [0, 1] each.
  eqSpectra: { key: number; value: number[] };
  // Vocoder modulator envelopes per active band, [0, 1].
  vocoderBands: { key: number; value: number[] };
  arpeggiatorStates: { key: number; value: ArpeggiatorLiveState };
  chordStates: { key: number; value: ChordLiveState };
  // MIDI Clock pulse LED, 1 lit, 0 dark.
  midiClockLeds: { key: number; value: number };
  // MIDI to Control outputs: Pitch, Velocity, CC, Aftertouch, Bend.
  midiToControlValues: { key: number; value: number[] };
  // MIDI Transpose / MIDI Velocity: the Note Ons new since the last tick.
  midiNoteActivity: { key: number; value: MidiNoteActivityLive };
  granularStates: { key: number; value: GranularLiveState };
  pitchTrackerStates: { key: number; value: PitchTrackerLiveState };
  envelopeFollowerStates: { key: number; value: EnvelopeFollowerLiveState };
  stereoUtilityStates: { key: number; value: StereoUtilityLiveState };
  meterNodeState: { key: number; value: MeterNodeLiveState };
  recorderStates: { key: number; value: RecorderLiveState };
  hardwareInputStates: { key: number; value: HardwareInputLiveState };
  mixerRecordStates: { key: number; value: MixerRecordLiveState };
  midiRecorderStates: { key: number; value: MidiRecorderLiveState };
  resamplerStates: { key: number; value: ResamplerLiveState };
  looperStates: { key: number; value: LooperLiveState };
  // Accumulated capture waveforms, keyed by node id.
  recorderWaveforms: { key: number; value: LiveWaveform };
  resamplerWaveforms: { key: number; value: LiveWaveform };
  // The transport position push: two scalars under fixed keys.
  transport: { key: TransportKey; value: number };
  // Open automation takes, keyed by lane key.
  recordingTakes: { key: string; value: LiveRecordingTake };
  // The one sample preview player, under a fixed key.
  samplePreview: { key: "current"; value: SamplePreviewLiveState };
}

export type LiveChannel = keyof LiveChannelMap;
export type LiveKey<C extends LiveChannel> = LiveChannelMap[C]["key"];
export type LiveValue<C extends LiveChannel> = LiveChannelMap[C]["value"];
export type LiveSnapshot<C extends LiveChannel> = Readonly<Partial<Record<LiveKey<C>, LiveValue<C>>>>;

type Listener = () => void;

// Same keys, values Object.is equal or equal primitive arrays.
// The payloads nest nothing deeper.
function contentEqual(a: unknown, b: unknown): boolean {
  if (Object.is(a, b)) return true;
  if (typeof a !== "object" || typeof b !== "object" || a === null || b === null) return false;
  if (Array.isArray(a) || Array.isArray(b)) {
    if (!Array.isArray(a) || !Array.isArray(b) || a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (!Object.is(a[i], b[i])) return false;
    return true;
  }
  const ao = a as Record<string, unknown>;
  const bo = b as Record<string, unknown>;
  let aCount = 0;
  for (const k in ao) {
    aCount++;
    if (!(k in bo)) return false;
    const av = ao[k];
    const bv = bo[k];
    if (Object.is(av, bv)) continue;
    if (!Array.isArray(av) || !Array.isArray(bv) || av.length !== bv.length) return false;
    for (let i = 0; i < av.length; i++) if (!Object.is(av[i], bv[i])) return false;
  }
  let bCount = 0;
  for (const _ in bo) bCount++;
  return aCount === bCount;
}

const STRUCTURAL_CHANNELS: ReadonlySet<LiveChannel> = new Set<LiveChannel>([
  "midiSwitchState",
  "audioSwitchState",
  "filterSpectra",
  "eqSpectra",
  "vocoderBands",
  "saturationStates",
  "saturationCurves",
  "arpeggiatorStates",
  "chordStates",
  "granularStates",
  "pitchTrackerStates",
  "envelopeFollowerStates",
  "stereoUtilityStates",
  "midiToControlValues",
  "midiNoteActivity",
  "meterNodeState",
  "recorderStates",
  "hardwareInputStates",
  "mixerRecordStates",
  "midiRecorderStates",
  "resamplerStates",
  "looperStates",
  "samplePreview",
]);

interface ChannelState {
  snapshot: Record<string, unknown>;
  // Spots a removed key without a second pass.
  keyCount: number;
  keyListeners: Map<string, Set<Listener>>;
  channelListeners: Set<Listener>;
  structural: boolean;
}

const EMPTY: Record<string, unknown> = Object.freeze({}) as Record<string, unknown>;
const channels = new Map<LiveChannel, ChannelState>();

function stateOf(channel: LiveChannel): ChannelState {
  let s = channels.get(channel);
  if (s === undefined) {
    s = {
      snapshot: EMPTY,
      keyCount: 0,
      keyListeners: new Map(),
      channelListeners: new Set(),
      structural: STRUCTURAL_CHANNELS.has(channel),
    };
    channels.set(channel, s);
  }
  return s;
}

function callListener(l: Listener): void {
  try {
    l();
  } catch (err) {
    // One throwing consumer must not starve the rest.
    console.error("liveStore listener threw", err);
  }
}

function notifySet(set: Set<Listener> | undefined): void {
  if (set === undefined) return;
  if (set.size === 1) {
    // The common case, so no copy.
    // A listener unsubscribing itself does not disturb this loop.
    for (const l of set) callListener(l);
    return;
  }
  // Copy: listeners may subscribe or unsubscribe during delivery.
  for (const l of Array.from(set)) callListener(l);
}

/**
 * Replaces a channel's snapshot. Notifies listeners of changed or
 * removed keys. Wide listeners run once after.
 */
export function publish<C extends LiveChannel>(channel: C, next: LiveSnapshot<C>): void {
  const state = stateOf(channel);
  const prev = state.snapshot;
  const incoming = next as Record<string, unknown>;
  let changed: string[] | null = null;
  let incomingCount = 0;
  // Keys of `incoming` that `prev` did not have at all.
  let fresh = 0;

  for (const k in incoming) {
    incomingCount++;
    const nv = incoming[k];
    const pv = prev[k];
    if (Object.is(pv, nv)) {
      if (pv === undefined && !(k in prev)) fresh++;
      continue;
    }
    if (pv === undefined) {
      if (!(k in prev)) fresh++;
    } else if (state.structural && contentEqual(pv, nv)) {
      // Same content: keep the old reference so the snapshot stays stable.
      incoming[k] = pv;
      continue;
    }
    (changed ??= []).push(k);
  }
  // Skip pass two unless a prev key went unmatched.
  if (incomingCount - fresh < state.keyCount) {
    for (const k in prev) {
      if (!(k in incoming)) (changed ??= []).push(k);
    }
  }

  state.snapshot = incoming;
  state.keyCount = incomingCount;
  if (changed === null) return;

  if (state.keyListeners.size > 0) {
    for (const k of changed) notifySet(state.keyListeners.get(k));
  }
  notifySet(state.channelListeners);
}

/** One key's current value, or undefined. */
export function get<C extends LiveChannel>(channel: C, key: LiveKey<C>): LiveValue<C> | undefined {
  return stateOf(channel).snapshot[key as string | number] as LiveValue<C> | undefined;
}

/** The channel's whole current snapshot. Immutable; replaced, never mutated. */
export function getChannel<C extends LiveChannel>(channel: C): LiveSnapshot<C> {
  return stateOf(channel).snapshot as LiveSnapshot<C>;
}

/** Calls `cb` whenever this one key's value changes. Returns an unsubscribe function. */
export function subscribe<C extends LiveChannel>(channel: C, key: LiveKey<C>, cb: Listener): () => void {
  const state = stateOf(channel);
  const k = String(key);
  let set = state.keyListeners.get(k);
  if (set === undefined) {
    set = new Set();
    state.keyListeners.set(k, set);
  }
  set.add(cb);
  return () => {
    const current = state.keyListeners.get(k);
    if (current === undefined) return;
    current.delete(cb);
    if (current.size === 0) state.keyListeners.delete(k);
  };
}

/** Calls `cb` once per publish that changed the channel. */
export function subscribeChannel<C extends LiveChannel>(channel: C, cb: Listener): () => void {
  const state = stateOf(channel);
  state.channelListeners.add(cb);
  return () => {
    state.channelListeners.delete(cb);
  };
}

export const liveStore = { publish, get, getChannel, subscribe, subscribeChannel };
