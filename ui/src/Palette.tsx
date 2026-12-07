/**
 * Sidebar of draggable entries: Nodes, Plugins and Files tabs.
 *
 * Drags carry the kind under DRAG_MIME_TYPE.
 * A second MIME entry carries the plugin or path.
 */
import { useEffect, useRef, useState } from "react";
import { useGraphStore } from "@/store";
import type { AvailablePluginDescriptor, PaletteNodeKind, PresetEntry } from "@/types";
import { KIND_FAMILY, type KindFamily } from "@/lib/kindFamily";
import { FilesTab } from "@/FileBrowser";
import { confirmDialog } from "@/ConfirmDialog";

// Drag payload kinds. "group" is not a PaletteNodeKind.
export type DragKind = PaletteNodeKind | "group";

// Exported so ContextMenu.tsx shares these labels.
export const LABELS: Record<PaletteNodeKind, string> = {
  gain: "Gain",
  pan: "Pan",
  mixer: "Mixer",
  output: "Output",
  hardwareInput: "Hardware Input",
  pianoroll: "Piano Roll",
  sequencer: "Sequencer",
  pianoInput: "Piano Input",
  midiOutput: "MIDI Output",
  plugin: "Plugin",
  sampler: "Sampler",
  drumKit: "Drum Kit",
  drumSynth: "Drum Synth",
  drumPattern: "Drum Pattern",
  oscillator: "Oscillator",
  filter: "Filter",
  parametricEq: "Parametric EQ",
  compressor: "Compressor",
  limiter: "Limiter",
  gate: "Gate / Expander",
  vocoder: "Vocoder",
  saturation: "Saturation",
  chorus: "Chorus",
  phaser: "Phaser",
  flanger: "Flanger",
  pitchShifter: "Pitch Shifter",
  reverb: "Reverb",
  stereoutility: "Stereo Utility",
  meter: "Meter",
  lfo: "LFO",
  envelope: "Envelope",
  curveLfo: "Custom Curve",
  envelopeFollower: "Envelope Follower",
  midiToControl: "MIDI to Control",
  midiSwitch: "MIDI Clips",
  audioSwitch: "Audio Clips",
  modSwitch: "Mod Clips",
  noiseModulator: "Noise",
  scaleFit: "Scale Fit",
  arpeggiator: "Arpeggiator",
  pitchTracker: "Pitch Tracker",
  math: "Math",
  granular: "Granular",
  midiTranspose: "MIDI Transpose",
  midiVelocity: "MIDI Velocity",
  midiSplitter: "MIDI Splitter",
  midiClock: "MIDI Clock",
  delay: "Delay",
  // Display label only. The kind stays "macro".
  macro: "Knob Macro",
  buttonMacro: "Button Macro",
  bandsplitter: "3-Band Splitter",
  stereosplitter: "Stereo Splitter",
  stereomerger: "Stereo Merger",
  fade: "Fade",
  recorder: "Recorder",
  midiRecorder: "MIDI Recorder",
  resampler: "Resampler",
  looper: "Looper",
  audioLoop: "Audio Loop",
  note: "Note",
  tunnelIn: "Tunnel In",
  tunnelOut: "Tunnel Out",
};

const DESCRIPTIONS: Record<PaletteNodeKind, string> = {
  gain: "Audio in → out, one level knob",
  pan: "Audio in → out, one pan knob",
  mixer: "Two audio ins → one out — gains another input once every one is wired, up to 16",
  output: "The system's default audio device",
  hardwareInput: "Audio from your interface or mic: pick the channels on the node, set the input device in Settings > Audio",
  pianoroll: "A looping MIDI pattern — wire its MIDI out into a plugin's MIDI in",
  sequencer: "A fixed-pitch (C3) step gate sequencer — wire its MIDI out into a Sampler",
  pianoInput: "Forwards a hardware MIDI controller's notes, CC and pitch-bend — pick the input device on the node, wire its MIDI Out into an instrument",
  midiOutput: "Sends MIDI to a hardware synth or interface: pick the output device on the node, optionally with MIDI clock and a channel override",
  plugin: "Empty plugin slot — pick a VST3/CLAP after adding",
  sampler: "MIDI-triggered instrument — load a sample, wire a MIDI source into it",
  drumKit: "16 sample pads on notes C1 to D#2, mixed to one stereo out; any pad can get its own output port",
  drumSynth: "One synthesized drum, no samples: Kick, Snare, Clap, Rim, Hat, Cymbal, Tom or Cowbell, each with its own knobs. Played like a Sampler; a kit is several nodes",
  drumPattern: "16-lane drum step pattern on notes C1 to D#2, with swing; wire its MIDI out into a Drum Kit",
  oscillator: "Polyphonic synth: two oscillators and a sub, stereo unison, mono and glide, ADSR, audio-rate FM",
  filter: "Multi-mode resonant filter — low/high/band-pass, cutoff, resonance",
  parametricEq: "8-band parametric EQ — bell, shelves, cuts up to 48 dB/oct, notch; drag the curve, live analyzer behind it",
  compressor: "Dynamics compressor — threshold, ratio, attack, release, makeup gain",
  limiter: "Lookahead brickwall limiter — input gain, ceiling, release, 0 to 10 ms lookahead",
  gate: "Noise gate or downward expander with a sidechain input — threshold, range, ratio, attack, hold, release, hysteresis",
  vocoder: "Channel vocoder: a voice on Modulator shapes the Carrier In, or a built-in saw or noise. 8 to 32 bands, formant shift, sibilance, freeze",
  saturation: "Multi-mode saturation: two morphing shapers, a drawn Custom curve, feedback, dynamics, tone shaping and up to 16x oversampling",
  chorus: "Modulated delay-line chorus — free or tempo-synced rate, depth, delay, feedback, stereo, mix",
  phaser: "Swept allpass phaser, 2 to 12 stages — free or tempo-synced rate, depth, freq, feedback, stereo, mix",
  flanger: "Short swept delay flanger — free or tempo-synced rate, depth, delay, feedback (negative for hollow), stereo, mix",
  pitchShifter: "Shifts pitch, keeps timing: semitones, fine, feedback, mix. Live mode has no latency, Window sets its grain; HQ mode is smoother on chords",
  reverb: "FDN reverb with Room, Chamber, Hall, Plate and Ambient modes, early reflections, bass decay, synced pre-delay, ducking, shimmer and a Wet Out",
  stereoutility: "Mid/side width, phase invert, and output trim",
  meter: "Advanced dB meter — Peak and RMS gauges with dB graduation, passes audio through unchanged",
  lfo: "Control-rate modulation source — wire its Mod Out into another node's mapped parameter",
  envelope: "Tempo-synced or free-running ADSR modulation source — retriggerable over MIDI, wire its Mod Out into another node's mapped parameter",
  envelopeFollower: "Audio in → modulation out: tracks the input's level, Peak or RMS. Gain, Attack, Release, Floor",
  midiToControl: "MIDI in → modulation out: note pitch, velocity, one CC, aftertouch and pitch bend, with Smooth",
  curveLfo: "Free-running or tempo-synced modulation source with a hand-drawn waveform — wire its Mod Out into another node's mapped parameter",
  midiSwitch: "Several MIDI ins, one out — switches which one plays on a grid boundary or a Trigger In signal",
  audioSwitch: "Several audio ins, one out — crossfades to whichever plays on a grid boundary or a Trigger In signal",
  modSwitch: "Several modulation ins, one out. Glides to whichever plays on a grid boundary, a Sequence step or a Trigger In signal",
  noiseModulator: "Free-running or tempo-synced sample & hold noise — wire its Mod Out into another node's mapped parameter",
  scaleFit: "MIDI in → out, snapping every note's pitch to a musical scale. Key and Chord inputs change the scale live",
  arpeggiator: "MIDI in → out, playing held notes one at a time on the beat — Up/Down/Random/Chord, Rate, Octaves, Gate, Swing, Latch",
  pitchTracker: "Audio in → MIDI out: follows a monophonic voice or instrument and plays its notes. Range, Threshold, Confidence, Min Length",
  midiTranspose: "MIDI in → out, shifting every note's pitch by a fixed number of semitones",
  midiVelocity: "MIDI in → out, reshaping every note's velocity: Scale, Offset, then a Min/Max range",
  midiSplitter: "MIDI in → 2 to 8 outs, splitting notes by key, velocity or channel, or round-robin across voices",
  midiClock: "Clock pulses as MIDI notes, on the beat grid or every N ms: Rate, Gate, Pitch, Velocity, plus a Reset input",
  delay: "Ableton-Delay-style stereo delay — Sync/Link, Ping Pong, a feedback-loop filter, Freeze, Mix",
  granular: "Granular synth — grains from a loaded sample or the live Audio In, played by MIDI or a free-running Drone",
  math: "2 to 8 modulation signals in, one out: Add, Subtract, Multiply, Min, Max, Average, Difference, Abs, Invert, Quantize, Sample & Hold, Compare, then Scale and Offset",
  macro: "Up to 16 renameable knobs, each with its own Mod Out — wire one into any node's mapped parameter. See also Button Macro, for momentary press/release instead of a draggable value",
  buttonMacro: "Up to 16 renameable momentary buttons, each with its own Control Out AND Midi Out — press-and-hold on canvas or a mapped MIDI pad/note",
  bandsplitter: "Splits audio into Low/Mid/High bands — crossover frequencies, curve steepness, per-band output gain",
  stereosplitter: "Splits a stereo signal into independent Left and Right mono outputs",
  stereomerger: "Combines independent Left and Right mono inputs into one stereo output",
  fade: "Equal-power crossfade between two audio inputs, one balance knob",
  recorder: "Audio in → out passthrough — arm it to capture the signal to a WAV file while transport plays",
  midiRecorder: "MIDI in → out passthrough — arm it to capture the signal as this node's own pattern while transport plays",
  looper: "Live looper — record a loop, overdub layers, undo the last one; Free or locked to the bar grid",
  resampler: "Feedback-safe capture — arm it to record a section on the beat grid, then trigger it back as a one-shot while transport keeps running",
  audioLoop: "Multitrack sample arrangement — drag samples onto tracks, play back on a loop or one-shot, by MIDI trigger or the transport",
  note: "A text annotation for the canvas, no inputs or outputs; double-click to edit",
  tunnelIn: "Sends audio, MIDI or modulation to every Tunnel Out on the same channel, no cable needed. Several Ins on one channel are summed",
  tunnelOut: "Receives whatever the Tunnel Ins on its channel send, with no added latency",
};

// Display grouping only. Each kind appears once.
export const CATEGORIES: { name: string; kinds: PaletteNodeKind[] }[] = [
  { name: "I/O", kinds: ["output", "hardwareInput", "recorder", "resampler", "looper"] },
  { name: "Mixing", kinds: ["gain", "pan", "fade", "mixer", "stereoutility", "audioSwitch", "stereosplitter", "stereomerger"] },
  { name: "Effects", kinds: ["filter", "parametricEq", "compressor", "limiter", "gate", "saturation", "vocoder", "chorus", "phaser", "flanger", "pitchShifter", "reverb", "delay", "bandsplitter"] },
  { name: "MIDI", kinds: ["pianoroll", "sequencer", "drumPattern", "pianoInput", "midiOutput", "midiSwitch", "arpeggiator", "pitchTracker", "scaleFit", "midiTranspose", "midiVelocity", "midiSplitter", "midiClock", "midiRecorder"] },
  { name: "Instruments", kinds: ["sampler", "drumKit", "drumSynth", "granular", "oscillator", "plugin", "audioLoop"] },
  { name: "Modulation", kinds: ["lfo", "envelope", "envelopeFollower", "midiToControl", "curveLfo", "noiseModulator", "math", "modSwitch", "macro", "buttonMacro"] },
  { name: "Utility", kinds: ["meter", "tunnelIn", "tunnelOut", "note"] },
];

// One glyph per kind, in its cable colour.
// Colours come from lib/kindFamily.ts.
function GainIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden>
      <path d="M2 13 L14 3 L14 13 Z" fill="currentColor" />
    </svg>
  );
}

// A puck off-centre on an L..R track.
function PanIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M2.2 8 H13.8" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" opacity="0.45" />
      <path d="M2.2 6.2 V9.8" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" opacity="0.6" />
      <path d="M13.8 6.2 V9.8" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" opacity="0.6" />
      <circle cx="10.2" cy="8" r="2" fill="currentColor" />
    </svg>
  );
}

function MixerIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden>
      <line x1="4" y1="3" x2="4" y2="13" stroke="currentColor" strokeWidth="1.2" opacity="0.4" />
      <line x1="8" y1="3" x2="8" y2="13" stroke="currentColor" strokeWidth="1.2" opacity="0.4" />
      <line x1="12" y1="3" x2="12" y2="13" stroke="currentColor" strokeWidth="1.2" opacity="0.4" />
      <circle cx="4" cy="9" r="1.6" fill="currentColor" />
      <circle cx="8" cy="5" r="1.6" fill="currentColor" />
      <circle cx="12" cy="11" r="1.6" fill="currentColor" />
    </svg>
  );
}

function OutputIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden>
      <path d="M3 6.5 H5.5 L8.5 3.5 V12.5 L5.5 9.5 H3 Z" fill="currentColor" />
      <path d="M11 5.5 Q13.5 8 11 10.5" stroke="currentColor" strokeWidth="1.3" fill="none" strokeLinecap="round" />
    </svg>
  );
}

export function PianoRollIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden>
      <rect x="2" y="3" width="12" height="10" rx="1" fill="none" stroke="currentColor" strokeWidth="1.2" />
      <rect x="4.3" y="3" width="1.8" height="5.5" fill="currentColor" />
      <rect x="7.1" y="3" width="1.8" height="5.5" fill="currentColor" />
      <rect x="9.9" y="3" width="1.8" height="5.5" fill="currentColor" />
    </svg>
  );
}

// DIN socket: the one physical controller node.
function PianoInputIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <circle cx="8" cy="8" r="6" stroke="currentColor" strokeWidth="1.2" />
      <circle cx="4.6" cy="8.4" r="1" fill="currentColor" />
      <circle cx="5.7" cy="5.5" r="1" fill="currentColor" />
      <circle cx="8" cy="4.4" r="1" fill="currentColor" />
      <circle cx="10.3" cy="5.5" r="1" fill="currentColor" />
      <circle cx="11.4" cy="8.4" r="1" fill="currentColor" />
    </svg>
  );
}

// DIN socket with an outgoing arrow.
function MidiOutputIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <circle cx="6.5" cy="8" r="5" stroke="currentColor" strokeWidth="1.2" />
      <circle cx="3.9" cy="8.3" r="0.9" fill="currentColor" />
      <circle cx="6.5" cy="5.2" r="0.9" fill="currentColor" />
      <circle cx="9.1" cy="8.3" r="0.9" fill="currentColor" />
      <path d="M12.2 8h3M13.6 6.4 15.2 8l-1.6 1.6" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
    </svg>
  );
}

// XLR socket: the physical audio input.
function HardwareInputIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <circle cx="8" cy="8" r="6" stroke="currentColor" strokeWidth="1.2" />
      <circle cx="5.3" cy="6.6" r="1.1" fill="currentColor" />
      <circle cx="10.7" cy="6.6" r="1.1" fill="currentColor" />
      <circle cx="8" cy="10.6" r="1.1" fill="currentColor" />
    </svg>
  );
}

function SequencerIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden>
      <rect x="1.5" y="5" width="2.4" height="6" rx="0.5" fill="none" stroke="currentColor" strokeWidth="1.2" />
      <rect x="5.2" y="5" width="2.4" height="6" rx="0.5" fill="currentColor" />
      <rect x="8.9" y="5" width="2.4" height="6" rx="0.5" fill="none" stroke="currentColor" strokeWidth="1.2" />
      <rect x="12.6" y="5" width="2.4" height="6" rx="0.5" fill="currentColor" />
    </svg>
  );
}

function MidiSwitchIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <circle cx="2.5" cy="4" r="1.3" fill="currentColor" />
      <circle cx="2.5" cy="12" r="1.3" fill="none" stroke="currentColor" strokeWidth="1.2" />
      <path d="M4 4 L11 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M4 12 L11 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" strokeOpacity="0.35" />
      <path d="M11 8 L14.5 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <circle cx="14.5" cy="8" r="1.1" fill="currentColor" />
    </svg>
  );
}

// MidiSwitch's shape with audio bars instead of dots.
function AudioSwitchIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <rect x="1.3" y="2.6" width="2.2" height="3" rx="0.6" fill="currentColor" />
      <rect x="1.3" y="10.4" width="2.2" height="3" rx="0.6" fill="currentColor" fillOpacity="0.35" />
      <path d="M3.5 4.1 L11 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M3.5 11.9 L11 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" strokeOpacity="0.35" />
      <path d="M11 8 L13.4 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <rect x="13.4" y="6.5" width="2.2" height="3" rx="0.6" fill="currentColor" />
    </svg>
  );
}

// Switch shape with waves, for modulation.
function ModSwitchIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M0.8 4.2 Q1.7 2.4 2.6 4.2 T4.4 4.2" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" />
      <path d="M0.8 11.8 Q1.7 10 2.6 11.8 T4.4 11.8" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeOpacity="0.35" />
      <path d="M4.4 4.2 L11 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M4.4 11.8 L11 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" strokeOpacity="0.35" />
      <path d="M11 8 L14.5 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <circle cx="14.5" cy="8" r="1.1" fill="currentColor" />
    </svg>
  );
}

function PluginIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden>
      <line x1="6.5" y1="2" x2="6.5" y2="6.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <line x1="9.5" y1="2" x2="9.5" y2="6.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <rect x="4.5" y="6.5" width="7" height="5.5" rx="1.2" fill="none" stroke="currentColor" strokeWidth="1.3" />
      <line x1="8" y1="12" x2="8" y2="14.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
    </svg>
  );
}

export function SamplerIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden>
      <line x1="2" y1="6" x2="2" y2="10" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
      <line x1="4.4" y1="4" x2="4.4" y2="12" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
      <line x1="6.8" y1="6.5" x2="6.8" y2="9.5" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
      <line x1="9.2" y1="2.5" x2="9.2" y2="13.5" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
      <line x1="11.6" y1="5" x2="11.6" y2="11" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
      <line x1="14" y1="6.5" x2="14" y2="9.5" stroke="currentColor" strokeWidth="1.5" strokeLinecap="round" />
    </svg>
  );
}

// A 2x2 pad grid.
function DrumKitIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none" stroke="currentColor" strokeWidth="1.3">
      <rect x="2" y="2" width="5" height="5" rx="1" />
      <rect x="9" y="2" width="5" height="5" rx="1" fill="currentColor" />
      <rect x="2" y="9" width="5" height="5" rx="1" fill="currentColor" />
      <rect x="9" y="9" width="5" height="5" rx="1" />
    </svg>
  );
}

// A struck drum head and its decay.
function DrumSynthIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none" stroke="currentColor" strokeWidth="1.3">
      <ellipse cx="8" cy="5" rx="5.5" ry="2" />
      <path d="M2.5 5 V10.5 C2.5 11.6 5 12.5 8 12.5 C11 12.5 13.5 11.6 13.5 10.5 V5" />
    </svg>
  );
}

// Three lanes of steps.
function DrumPatternIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="currentColor">
      <rect x="1.5" y="2.5" width="2.5" height="2.5" />
      <rect x="9.5" y="2.5" width="2.5" height="2.5" />
      <rect x="5.5" y="6.75" width="2.5" height="2.5" />
      <rect x="13" y="6.75" width="2.5" height="2.5" opacity="0.5" />
      <rect x="1.5" y="11" width="2.5" height="2.5" />
      <rect x="5.5" y="11" width="2.5" height="2.5" />
      <rect x="9.5" y="11" width="2.5" height="2.5" />
      <rect x="13" y="11" width="2.5" height="2.5" />
    </svg>
  );
}

// Grain dots. Unlike SamplerIcon's bars.
function GranularIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="currentColor">
      <circle cx="8" cy="8" r="1.9" />
      <circle cx="4.6" cy="6.2" r="1.3" />
      <circle cx="11.2" cy="9.6" r="1.4" />
      <circle cx="10.4" cy="4.6" r="1" />
      <circle cx="5.4" cy="11" r="1" />
      <circle cx="2" cy="9" r="0.7" opacity="0.6" />
      <circle cx="14" cy="6.4" r="0.7" opacity="0.6" />
      <circle cx="8.4" cy="13.2" r="0.6" opacity="0.6" />
      <circle cx="7.6" cy="2.6" r="0.6" opacity="0.6" />
    </svg>
  );
}

// Two whole saw cycles.
function OscillatorIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1.6 11.6 L7.7 4.4 L7.7 11.6 L13.8 4.4 L13.8 11.6"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}

function FilterIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1.5 5 C5 5 6 5 7.5 8 C9 11 11 13 14.5 13"
        stroke="currentColor"
        strokeWidth="1.4"
        strokeLinecap="round"
      />
    </svg>
  );
}

// Cut, bell and shelf curve with handles.
function ParametricEqIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1.5 13 C3 9 3.5 8 5 8 C6.5 8 7 4 8.5 4 C10 4 10 8 11.5 8 C13 8 13 10 14.5 10"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
      />
      <circle cx="8.5" cy="4" r="1.4" fill="currentColor" />
      <circle cx="14" cy="10" r="1.1" fill="currentColor" opacity="0.7" />
    </svg>
  );
}

function CompressorIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden>
      <path d="M4.5 3 L11.5 3 L8 7 Z" fill="currentColor" />
      <path d="M4.5 13 L11.5 13 L8 9 Z" fill="currentColor" />
    </svg>
  );
}

// A wave pressed flat under a ceiling.
function LimiterIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M1.5 3.5 H14.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <path
        d="M1.5 12 C3 12 3.4 5.5 5 5.5 H11 C12.6 5.5 13 12 14.5 12"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}

// A burst through a gate, then flat.
function GateIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1.5 8 L3 4 L4.5 12 L6 3.5 L7.5 12.5 L9 8 H14.5"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
      <path d="M10.5 2.5 V13.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" opacity="0.6" />
    </svg>
  );
}

// Band bars under a voice contour.
function VocoderIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      {[2.5, 5, 7.5, 10, 12.5].map((x, i) => (
        <path
          key={x}
          d={`M${x} 14 V${[10, 6, 8, 4.5, 9][i]}`}
          stroke="currentColor"
          strokeWidth="1.6"
          strokeLinecap="round"
        />
      ))}
      <path
        d="M1.5 6 C3.5 2 5.5 2.5 7.5 5 S11.5 1.5 14.5 5"
        stroke="currentColor"
        strokeWidth="1.1"
        strokeLinecap="round"
        opacity="0.6"
      />
    </svg>
  );
}

// Peaks and troughs squashed: soft clipping.
function SaturationIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1 8 C1 4.2 2.4 3.4 4 3.4 H6.6 C8.2 3.4 8.2 12.6 9.8 12.6 H12.4 C14 12.6 15 11.8 15 8"
        stroke="currentColor"
        strokeWidth="1.4"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}

function ChorusIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1 6 C3 3 5 9 7 6 C9 3 11 9 13 6 C13.7 5.6 14.3 5.7 15 6"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
      />
      <path
        d="M1 10.5 C3 7.5 5 13.5 7 10.5 C9 7.5 11 13.5 13 10.5"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        opacity="0.5"
      />
    </svg>
  );
}

// A response line with moving notches.
function PhaserIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1 5 H3.5 C4.5 5 4.8 12 5.5 12 C6.2 12 6.5 5 7.5 5 H8.5"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
      <path
        d="M8.5 5 C9.5 5 9.8 12 10.5 12 C11.2 12 11.5 5 12.5 5 H15"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        strokeLinejoin="round"
        opacity="0.5"
      />
    </svg>
  );
}

// Comb teeth under a sweep arrow.
function FlangerIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1 7 L2.5 13 L4 7 L5.5 13 L7 7 L8.5 13 L10 7 L11.5 13 L13 7 L14.5 13"
        stroke="currentColor"
        strokeWidth="1.2"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
      <path d="M3 3 H13 M11 1.5 L13 3 L11 4.5" stroke="currentColor" strokeWidth="1.1" strokeLinecap="round" strokeLinejoin="round" opacity="0.55" />
    </svg>
  );
}

// Two notes joined by an up arrow.
function PitchShifterIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M1.5 12.5 H6 M10 5.5 H14.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <path
        d="M6.5 11 L9.5 7 M7.2 7 H9.5 V9.3"
        stroke="currentColor"
        strokeWidth="1.1"
        strokeLinecap="round"
        strokeLinejoin="round"
        opacity="0.55"
      />
    </svg>
  );
}

function ReverbIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <circle cx="2.5" cy="8" r="1.3" fill="currentColor" stroke="none" />
      <path d="M5.5 4.5 A5 3.5 0 0 1 5.5 11.5" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path
        d="M8.5 2.5 A7.5 5.5 0 0 1 8.5 13.5"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        opacity="0.6"
      />
      <path
        d="M11.5 1 A10.5 7 0 0 1 11.5 15"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        opacity="0.35"
      />
    </svg>
  );
}

function DelayIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      {/* Decaying echo bars. */}
      <rect x="1.5" y="6" width="2.4" height="8" fill="currentColor" />
      <rect x="6.8" y="8.5" width="2.4" height="5.5" fill="currentColor" opacity="0.6" />
      <rect x="12.1" y="10.5" width="2.4" height="3.5" fill="currentColor" opacity="0.35" />
    </svg>
  );
}

// One input splitting into three bands.
function BandSplitterIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M1 8 L5 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M5 8 L11 3.5" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" opacity="0.55" />
      <path d="M5 8 L11 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M5 8 L11 12.5" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" opacity="0.85" />
      <path d="M11 3.5 L14.5 3.5" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" opacity="0.55" />
      <path d="M11 8 L14.5 8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M11 12.5 L14.5 12.5" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" opacity="0.85" />
    </svg>
  );
}

// Two strands unzipping.
// Not a fork: that reads as a switch.
// Both stay full opacity for the same reason.
function StereoSplitterIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M1.5 6.6 H5.5 C7.5 6.6 7.5 3.4 9.5 3.4 H14.5" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M1.5 9.4 H5.5 C7.5 9.4 7.5 12.6 9.5 12.6 H14.5" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
    </svg>
  );
}

// StereoSplitterIcon mirrored.
function StereoMergerIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M1.5 3.4 H6.5 C8.5 3.4 8.5 6.6 10.5 6.6 H14.5" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M1.5 12.6 H6.5 C8.5 12.6 8.5 9.4 10.5 9.4 H14.5" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
    </svg>
  );
}

function StereoUtilityIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <circle cx="6.3" cy="8" r="4.3" stroke="currentColor" strokeWidth="1.3" />
      <circle cx="9.7" cy="8" r="4.3" stroke="currentColor" strokeWidth="1.3" opacity="0.6" />
    </svg>
  );
}

// Crossfading lines.
function FadeIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M1.5 3 L14.5 13" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M1.5 13 L14.5 3" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" opacity="0.7" />
    </svg>
  );
}

// A VU needle.
function MeterIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M2.4 11.5 A5.6 5.6 0 0 1 13.6 11.5" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M8 11.5 L10.7 7.9" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <circle cx="8" cy="11.5" r="1.2" fill="currentColor" />
    </svg>
  );
}

function LfoIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1 8 C3 2 5 2 8 8 C11 14 13 14 15 8"
        stroke="currentColor"
        strokeWidth="1.4"
        strokeLinecap="round"
      />
    </svg>
  );
}

// ADSR trapezoid.
function EnvelopeIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1 14 L5 2 L7 6 L10 6 L14 14"
        stroke="currentColor"
        strokeWidth="1.4"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}

// Bars with a line riding their tops.
function EnvelopeFollowerIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M2 12 V10 M4.5 12 V5 M7 12 V7 M9.5 12 V9 M12 12 V6 M14.5 12 V10"
        stroke="currentColor"
        strokeWidth="1"
        strokeLinecap="round"
        opacity="0.55"
      />
      <path
        d="M1 9 C3 9 3.5 3 5 3 C7 3 8 6.5 10 7 C11.5 7.2 11.5 4 13 4 C14.5 4 14.5 8 15 8"
        stroke="currentColor"
        strokeWidth="1.4"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}

// Keyboard feeding value bars.
function MidiToControlIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <rect x="1.5" y="2.5" width="6" height="11" rx="1" stroke="currentColor" strokeWidth="1.2" />
      <path d="M4.5 2.5 V13.5" stroke="currentColor" strokeWidth="1" />
      <rect x="3.3" y="2.5" width="2.4" height="6" fill="currentColor" />
      <path d="M10 13 V9 M12.25 13 V5 M14.5 13 V7" stroke="currentColor" strokeWidth="1.6" strokeLinecap="round" />
    </svg>
  );
}

// An asymmetric drawn curve with a point.
function CurveLfoIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1 12 C3 12 3 3 6 3 C9 3 8 10 11 10 C13 10 13 5 15 5"
        stroke="currentColor"
        strokeWidth="1.4"
        strokeLinecap="round"
      />
      <circle cx="6" cy="3" r="1.4" fill="currentColor" />
    </svg>
  );
}

function NoiseModulatorIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1 8 L3 3 L5 12 L7 5 L9 11 L11 4 L13 10 L15 8"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}

// Knob stack for Macro; operator signs for Math.
function MathIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M4.5 1.5 V6.5 M2 4 H7" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M9.5 4 H14" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M2.5 10 L6.5 14 M6.5 10 L2.5 14" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path d="M9.5 11 H14 M9.5 13.5 H14" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
    </svg>
  );
}

function MacroIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <circle cx="4" cy="4" r="2.6" stroke="currentColor" strokeWidth="1.2" />
      <path d="M4 4 L4 1.9" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" />
      <circle cx="12" cy="4" r="2.6" stroke="currentColor" strokeWidth="1.2" />
      <path d="M12 4 L13.6 2.6" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" />
      <circle cx="8" cy="12" r="2.6" stroke="currentColor" strokeWidth="1.2" />
      <path d="M8 12 L6.4 10.6" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" />
    </svg>
  );
}

// Pad grid, two pressed.
function ButtonMacroIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <rect x="1.5" y="1.5" width="5.5" height="5.5" rx="1" fill="currentColor" fillOpacity="0.85" />
      <rect x="9" y="1.5" width="5.5" height="5.5" rx="1" fill="none" stroke="currentColor" strokeWidth="1.2" />
      <rect x="1.5" y="9" width="5.5" height="5.5" rx="1" fill="none" stroke="currentColor" strokeWidth="1.2" />
      <rect x="9" y="9" width="5.5" height="5.5" rx="1" fill="currentColor" fillOpacity="0.85" />
    </svg>
  );
}

function MidiTransposeIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M8 1.5 L11 5.5 L5 5.5 Z" fill="currentColor" />
      <path d="M8 14.5 L11 10.5 L5 10.5 Z" fill="currentColor" />
      <line x1="8" y1="6.5" x2="8" y2="9.5" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
    </svg>
  );
}

// Velocity stems.
function MidiVelocityIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <line x1="3" y1="14" x2="3" y2="10" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <line x1="8" y1="14" x2="8" y2="6.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <line x1="13" y1="14" x2="13" y2="3" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <circle cx="3" cy="9" r="1.5" fill="currentColor" />
      <circle cx="8" cy="5.5" r="1.5" fill="currentColor" />
      <circle cx="13" cy="2.5" r="1.5" fill="currentColor" />
    </svg>
  );
}

// One line forking into three.
function MidiSplitterIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M2 8h4M6 8c2 0 3-4.5 6-4.5M6 8h6M6 8c2 0 3 4.5 6 4.5"
        stroke="currentColor"
        strokeWidth="1.4"
        strokeLinecap="round"
      />
      <circle cx="13" cy="3.5" r="1.3" fill="currentColor" />
      <circle cx="13" cy="8" r="1.3" fill="currentColor" />
      <circle cx="13" cy="12.5" r="1.3" fill="currentColor" />
    </svg>
  );
}

// A metronome.
function MidiClockIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M5.5 2.5h5l2.5 11h-10z" stroke="currentColor" strokeWidth="1.3" strokeLinejoin="round" />
      <line x1="8" y1="11" x2="11" y2="4" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <circle cx="10" cy="6.3" r="1.1" fill="currentColor" />
    </svg>
  );
}

// Rising staircase: pitch quantization.
function ScaleFitIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1.5 13 H4.5 V10.3 H7.5 V7.6 H10.5 V4.9 H14"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}

// A wave resolving into notes.
function PitchTrackerIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path
        d="M1 8 C2 3.5 3 3.5 4 8 S6 12.5 7 8"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
      <rect x="9" y="9.5" width="3" height="2.4" rx="0.6" fill="currentColor" />
      <rect x="12.2" y="4.5" width="3" height="2.4" rx="0.6" fill="currentColor" />
    </svg>
  );
}

// Up/Down arp dots.
function ArpeggiatorIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="currentColor">
      <rect x="1" y="11.5" width="2.6" height="2.6" rx="0.6" />
      <rect x="4.2" y="8.5" width="2.6" height="2.6" rx="0.6" />
      <rect x="7.4" y="5.5" width="2.6" height="2.6" rx="0.6" />
      <rect x="10.6" y="2.5" width="2.6" height="2.6" rx="0.6" />
      <rect x="13" y="7" width="2.6" height="2.6" rx="0.6" opacity="0.55" />
    </svg>
  );
}

// Plain record dot.
function RecorderIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden>
      <circle cx="8" cy="8" r="5.5" fill="currentColor" />
    </svg>
  );
}

// Loop arrow around a record dot.
function ResamplerIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M3 5.2 A5.2 5.2 0 1 1 3 10.8" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path
        d="M3 10.8 L1.6 9.2 M3 10.8 L4.6 9.8"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
      <circle cx="8.4" cy="8" r="2.1" fill="currentColor" />
    </svg>
  );
}

// Closed loop arrow around a dot.
function LooperIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M12.8 6.2 A5.2 5.2 0 1 0 13.2 9" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" />
      <path
        d="M12.8 6.2 L13.4 3.9 M12.8 6.2 L10.6 5.6"
        stroke="currentColor"
        strokeWidth="1.3"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
      <circle cx="8" cy="8" r="2.1" fill="currentColor" />
    </svg>
  );
}

// Record dot with in and out arrows.
function MidiRecorderIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M1.5 8 H5" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" />
      <circle cx="8" cy="8" r="3" fill="currentColor" />
      <path d="M11 8 H13.6" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" />
      <path d="M11.8 6.2 L13.6 8 L11.8 9.8" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
    </svg>
  );
}

// Track rows.
function AudioLoopIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <rect x="1.5" y="2.5" width="8" height="2.4" rx="0.5" fill="currentColor" fillOpacity="0.35" stroke="currentColor" strokeWidth="1" />
      <rect x="1.5" y="6.8" width="11" height="2.4" rx="0.5" fill="currentColor" fillOpacity="0.35" stroke="currentColor" strokeWidth="1" />
      <rect x="1.5" y="11.1" width="6" height="2.4" rx="0.5" fill="currentColor" fillOpacity="0.35" stroke="currentColor" strokeWidth="1" />
    </svg>
  );
}

// Text lines, plain on purpose: not a device.
function NoteIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M2 4.5 H14" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <path d="M2 8 H14" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <path d="M2 11.5 H9.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
    </svg>
  );
}

// Into or out of an arch.
function TunnelInIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M1.5 9.5 H7" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <path d="M5 7 L7.5 9.5 L5 12" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" strokeLinejoin="round" />
      <path d="M9 13.5 V7.5 A2.75 2.75 0 0 1 14.5 7.5 V13.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
    </svg>
  );
}

function TunnelOutIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <path d="M1.5 13.5 V7.5 A2.75 2.75 0 0 1 7 7.5 V13.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <path d="M9 9.5 H14.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <path d="M12 7 L14.5 9.5 L12 12" stroke="currentColor" strokeWidth="1.3" strokeLinecap="round" strokeLinejoin="round" />
    </svg>
  );
}

// Dashed container, neutral: empty Groups have no cables.
export function GroupIcon() {
  return (
    <svg viewBox="0 0 16 16" width="14" height="14" aria-hidden fill="none">
      <rect x="1.5" y="1.5" width="13" height="13" rx="1.5" stroke="currentColor" strokeWidth="1.2" strokeDasharray="2.4 2" />
      <circle cx="5.5" cy="8" r="1.4" fill="currentColor" />
      <circle cx="10.5" cy="8" r="1.4" fill="currentColor" />
    </svg>
  );
}

// Each class only sets --palette-kind-color.
// lib/kindFamily.ts picks the family, as on canvas.
const familyClass = (family: KindFamily) => `palette--${family}`;
const NEUTRAL_CHIP = familyClass("neutral");

const ICON: Record<PaletteNodeKind, { Icon: React.ComponentType }> = {
  gain: { Icon: GainIcon },
  pan: { Icon: PanIcon },
  mixer: { Icon: MixerIcon },
  output: { Icon: OutputIcon },
  pianoroll: { Icon: PianoRollIcon },
  sequencer: { Icon: SequencerIcon },
  pianoInput: { Icon: PianoInputIcon },
  midiOutput: { Icon: MidiOutputIcon },
  hardwareInput: { Icon: HardwareInputIcon },
  plugin: { Icon: PluginIcon },
  sampler: { Icon: SamplerIcon },
  drumKit: { Icon: DrumKitIcon },
  drumSynth: { Icon: DrumSynthIcon },
  drumPattern: { Icon: DrumPatternIcon },
  oscillator: { Icon: OscillatorIcon },
  filter: { Icon: FilterIcon },
  parametricEq: { Icon: ParametricEqIcon },
  compressor: { Icon: CompressorIcon },
  limiter: { Icon: LimiterIcon },
  gate: { Icon: GateIcon },
  vocoder: { Icon: VocoderIcon },
  saturation: { Icon: SaturationIcon },
  chorus: { Icon: ChorusIcon },
  phaser: { Icon: PhaserIcon },
  flanger: { Icon: FlangerIcon },
  pitchShifter: { Icon: PitchShifterIcon },
  reverb: { Icon: ReverbIcon },
  stereoutility: { Icon: StereoUtilityIcon },
  meter: { Icon: MeterIcon },
  lfo: { Icon: LfoIcon },
  envelope: { Icon: EnvelopeIcon },
  curveLfo: { Icon: CurveLfoIcon },
  envelopeFollower: { Icon: EnvelopeFollowerIcon },
  midiToControl: { Icon: MidiToControlIcon },
  midiSwitch: { Icon: MidiSwitchIcon },
  audioSwitch: { Icon: AudioSwitchIcon },
  modSwitch: { Icon: ModSwitchIcon },
  noiseModulator: { Icon: NoiseModulatorIcon },
  scaleFit: { Icon: ScaleFitIcon },
  arpeggiator: { Icon: ArpeggiatorIcon },
  pitchTracker: { Icon: PitchTrackerIcon },
  midiTranspose: { Icon: MidiTransposeIcon },
  midiVelocity: { Icon: MidiVelocityIcon },
  midiSplitter: { Icon: MidiSplitterIcon },
  midiClock: { Icon: MidiClockIcon },
  delay: { Icon: DelayIcon },
  macro: { Icon: MacroIcon },
  math: { Icon: MathIcon },
  granular: { Icon: GranularIcon },
  buttonMacro: { Icon: ButtonMacroIcon },
  bandsplitter: { Icon: BandSplitterIcon },
  stereosplitter: { Icon: StereoSplitterIcon },
  stereomerger: { Icon: StereoMergerIcon },
  fade: { Icon: FadeIcon },
  recorder: { Icon: RecorderIcon },
  midiRecorder: { Icon: MidiRecorderIcon },
  resampler: { Icon: ResamplerIcon },
  looper: { Icon: LooperIcon },
  audioLoop: { Icon: AudioLoopIcon },
  note: { Icon: NoteIcon },
  tunnelIn: { Icon: TunnelInIcon },
  tunnelOut: { Icon: TunnelOutIcon },
};

export function KindIcon({ kind }: { kind: PaletteNodeKind }) {
  const { Icon } = ICON[kind];
  return (
    <span aria-hidden className="palette__kind-icon">
      <Icon />
    </span>
  );
}

// Matches the arrangement lane chevron.
export function Chevron({ open }: { open: boolean }) {
  return (
    <svg
      width="8"
      height="8"
      viewBox="0 0 8 8"
      aria-hidden
      className={`palette__chevron ${open ? "" : "palette__chevron--closed"}`}
    >
      <path d="M1 2.5 L4 5.5 L7 2.5" fill="none" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
    </svg>
  );
}

export function SearchIcon() {
  return (
    <svg viewBox="0 0 16 16" width="12" height="12" aria-hidden className="palette__search-icon">
      <circle cx="6.5" cy="6.5" r="4.5" fill="none" stroke="currentColor" strokeWidth="1.4" />
      <line x1="10" y1="10" x2="14.5" y2="14.5" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
    </svg>
  );
}

function ClearIcon() {
  return (
    <svg viewBox="0 0 10 10" width="8" height="8" aria-hidden>
      <line x1="1" y1="1" x2="9" y2="9" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
      <line x1="9" y1="1" x2="1" y2="9" stroke="currentColor" strokeWidth="1.4" strokeLinecap="round" />
    </svg>
  );
}

export const DRAG_MIME_TYPE = "application/loom-node-kind";
// Plugin drags: handleDrop instantiates this id.
export const DRAG_PLUGIN_ID_MIME_TYPE = "application/loom-plugin-id";
// Audio file drags: handleDrop loads it.
export const DRAG_SAMPLE_PATH_MIME_TYPE = "application/loom-sample-path";
// MIDI file drags: node and notes in one call.
export const DRAG_MIDI_PATH_MIME_TYPE = "application/loom-midi-path";
// JSON ProjectDragPayload, with kind="group".
// "group" turns off the splice preview.
export const DRAG_PROJECT_ITEMS_MIME_TYPE = "application/loom-project-items";
export interface ProjectDragPayload {
  projectPath: string;
  ids: number[];
}
// Preset drags create the node preloaded.
export const DRAG_PRESET_PATH_MIME_TYPE = "application/loom-preset-path";

// getData() is unreadable during dragover.
// So Canvas.tsx reads this live module binding.
export let draggingKind: DragKind | null = null;
// Setter: imported bindings can't be assigned.
export function setDraggingKind(kind: DragKind | null) {
  draggingKind = kind;
}

const ENTRY_CLASS = "palette__entry";

// Preset disclosure toggle.
// A sibling of the row, so clicks never start drags.
function DisclosureButton({ open, onClick, title }: { open: boolean; onClick: () => void; title: string }) {
  return (
    <button
      type="button"
      onClick={(e) => {
        // Stop dblclick bubbling, which would add a node.
        e.stopPropagation();
        onClick();
      }}
      className={`ghost-button palette__disclosure-button ${open ? "palette__disclosure-button--open" : ""}`}
      title={title}
    >
      <Chevron open={open} />
    </button>
  );
}

// One preset row: drag, rename or delete.
function PresetRow({
  entry,
  kindForDrag,
  groupKey,
  isPlugin,
}: {
  entry: PresetEntry;
  kindForDrag: DragKind;
  groupKey: string;
  isPlugin: boolean;
}) {
  const renamePreset = useGraphStore((s) => s.renamePreset);
  const deletePreset = useGraphStore((s) => s.deletePreset);

  const [isEditingName, setIsEditingName] = useState(false);
  const [localName, setLocalName] = useState(entry.name);
  const inputRef = useRef<HTMLInputElement>(null);

  useEffect(() => {
    if (!isEditingName) setLocalName(entry.name);
  }, [entry.name, isEditingName]);

  useEffect(() => {
    if (isEditingName) inputRef.current?.select();
  }, [isEditingName]);

  function commitName() {
    setIsEditingName(false);
    const trimmed = localName.trim();
    if (trimmed && trimmed !== entry.name) void renamePreset(entry.path, trimmed, groupKey, isPlugin);
    else setLocalName(entry.name);
  }

  return (
    <div
      draggable
      onDragStart={(e) => {
        e.dataTransfer.setData(DRAG_MIME_TYPE, kindForDrag);
        e.dataTransfer.setData(DRAG_PRESET_PATH_MIME_TYPE, entry.path);
        e.dataTransfer.effectAllowed = "move";
        draggingKind = kindForDrag;
      }}
      onDragEnd={() => {
        draggingKind = null;
      }}
      className="palette__preset-row"
    >
      {isEditingName ? (
        <input
          ref={inputRef}
          type="text"
          className="field-input palette__preset-row-input"
          value={localName}
          onChange={(e) => setLocalName(e.target.value)}
          onBlur={commitName}
          onKeyDown={(e) => {
            if (e.key === "Enter") e.currentTarget.blur();
            if (e.key === "Escape") {
              setLocalName(entry.name);
              setIsEditingName(false);
            }
          }}
        />
      ) : (
        <span
          className="truncate-fill palette__preset-row-name"
          onDoubleClick={() => setIsEditingName(true)}
          title="Double-click to rename"
        >
          {localName}
        </span>
      )}
      <button
        type="button"
        onClick={() => {
          void confirmDialog({ title: `Delete preset "${entry.name}"?`, confirmLabel: "Delete", danger: true }).then(
            (ok) => {
              if (ok) void deletePreset(entry.path, groupKey, isPlugin);
            }
          );
        }}
        className="palette__preset-row-delete"
        title="Delete preset"
      >
        ✕
      </button>
    </div>
  );
}

// Refetched on every open, catching new presets.
function PresetList({
  groupKey,
  isPlugin,
  kindForDrag,
}: {
  groupKey: string;
  isPlugin: boolean;
  kindForDrag: DragKind;
}) {
  const cacheKey = `${isPlugin ? "plugin" : "kind"}:${groupKey}`;
  const presets = useGraphStore((s) => s.presetsByGroupKey[cacheKey]);
  const fetchPresets = useGraphStore((s) => s.fetchPresets);

  useEffect(() => {
    void fetchPresets(groupKey, isPlugin);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [groupKey, isPlugin]);

  if (presets === undefined) return <p className="palette__preset-empty">Loading…</p>;
  if (presets.length === 0) return <p className="palette__preset-empty">No presets yet</p>;

  return (
    <div className="palette__preset-list">
      {presets.map((entry) => (
        <PresetRow key={entry.path} entry={entry} kindForDrag={kindForDrag} groupKey={groupKey} isPlugin={isPlugin} />
      ))}
    </div>
  );
}

function PaletteEntry({ kind }: { kind: PaletteNodeKind }) {
  const [presetsOpen, setPresetsOpen] = useState(false);
  const requestAddNodeAtCenter = useGraphStore((s) => s.requestAddNodeAtCenter);
  return (
    <div className={`palette__entry-block ${familyClass(KIND_FAMILY[kind])}`}>
      <div className="palette__entry-row">
        <div
          draggable
          onDragStart={(e) => {
            e.dataTransfer.setData(DRAG_MIME_TYPE, kind);
            e.dataTransfer.effectAllowed = "move";
            draggingKind = kind;
          }}
          onDragEnd={() => {
            draggingKind = null;
          }}
          onDoubleClick={() => requestAddNodeAtCenter(kind)}
          className={`${ENTRY_CLASS} palette__entry--fill`}
          title={`${DESCRIPTIONS[kind]} (double-click to add)`}
        >
          <KindIcon kind={kind} />
          <span className="truncate-fill palette__entry-label">{LABELS[kind]}</span>
          <DisclosureButton
            open={presetsOpen}
            onClick={() => setPresetsOpen((o) => !o)}
            title={presetsOpen ? "Hide presets" : "Show presets"}
          />
        </div>
      </div>
      {presetsOpen && <PresetList groupKey={kind} isPlugin={false} kindForDrag={kind} />}
    </div>
  );
}

// The "Group" row. Not PALETTE_KINDS-driven.
// Dragged bare it creates an empty group.
// Preset rows add a preset path, telling them apart.
function GroupPaletteEntry() {
  const [presetsOpen, setPresetsOpen] = useState(false);
  const requestAddNodeAtCenter = useGraphStore((s) => s.requestAddNodeAtCenter);
  return (
    <div className={`palette__entry-block ${NEUTRAL_CHIP}`}>
      <div className="palette__entry-row">
        <div
          draggable
          onDragStart={(e) => {
            e.dataTransfer.setData(DRAG_MIME_TYPE, "group");
            e.dataTransfer.effectAllowed = "move";
            draggingKind = "group";
          }}
          onDragEnd={() => {
            draggingKind = null;
          }}
          onDoubleClick={() => requestAddNodeAtCenter("group")}
          className={`${ENTRY_CLASS} palette__entry--fill`}
          title="An empty container — group nodes inside it, expose their params on its own box, nest groups within groups (double-click to add)"
        >
          <span aria-hidden className="palette__kind-icon">
            <GroupIcon />
          </span>
          <span className="truncate-fill palette__entry-label">Group</span>
          <DisclosureButton
            open={presetsOpen}
            onClick={() => setPresetsOpen((o) => !o)}
            title={presetsOpen ? "Hide presets" : "Show presets"}
          />
        </div>
      </div>
      {presetsOpen && <PresetList groupKey="group" isPlugin={false} kindForDrag="group" />}
    </div>
  );
}

// "group" isn't in CATEGORIES.
// Matched here and shown under "Utility".
const GROUP_LABEL = "Group";

// Collapse state lives in Palette, surviving tab switches.
// A search ignores it.
function NodesTab({
  query,
  collapsed,
  onToggleCategory,
}: {
  query: string;
  collapsed: ReadonlySet<string>;
  onToggleCategory: (name: string) => void;
}) {
  const q = query.trim().toLowerCase();
  const groupMatches = !q || GROUP_LABEL.toLowerCase().includes(q);
  const visible = CATEGORIES.filter(
    (cat) => cat.kinds.some((k) => !q || LABELS[k].toLowerCase().includes(q)) || (cat.name === "Utility" && groupMatches)
  );

  return (
    <div className="palette__nodes-tab">
      {visible.length === 0 && <p className="palette__empty-message">No matches</p>}
      {visible.map((cat) => {
        const kinds = cat.kinds.filter((k) => !q || LABELS[k].toLowerCase().includes(q));
        const withGroup = cat.name === "Utility" && groupMatches;
        const open = q !== "" || !collapsed.has(cat.name);
        return (
          <div key={cat.name} className="palette__category">
            <button
              type="button"
              className="palette__category-header"
              onClick={() => onToggleCategory(cat.name)}
              aria-expanded={open}
            >
              <Chevron open={open} />
              <span className="palette__category-name">{cat.name}</span>
              <span className="palette__category-count">{kinds.length + (withGroup ? 1 : 0)}</span>
            </button>
            {open && (
              <div className="palette__category-list">
                {kinds.map((k) => (
                  <PaletteEntry key={k} kind={k} />
                ))}
                {withGroup && <GroupPaletteEntry />}
              </div>
            )}
          </div>
        );
      })}
    </div>
  );
}

// One plugin row with its presets.
function PluginEntry({ plugin }: { plugin: AvailablePluginDescriptor }) {
  const [presetsOpen, setPresetsOpen] = useState(false);
  const setPluginFavorite = useGraphStore((s) => s.setPluginFavorite);
  const requestAddNodeAtCenter = useGraphStore((s) => s.requestAddNodeAtCenter);
  return (
    <div className={`palette__entry-block ${familyClass(KIND_FAMILY.plugin)}`}>
      <div className="palette__entry-row">
        <div
          draggable
          onDragStart={(e) => {
            e.dataTransfer.setData(DRAG_MIME_TYPE, "plugin");
            e.dataTransfer.setData(DRAG_PLUGIN_ID_MIME_TYPE, plugin.id);
            e.dataTransfer.effectAllowed = "move";
            draggingKind = "plugin";
          }}
          onDragEnd={() => {
            draggingKind = null;
          }}
          onDoubleClick={() => requestAddNodeAtCenter("plugin", plugin.id)}
          className={`${ENTRY_CLASS} palette__entry--fill`}
          title={`${plugin.vendor || "Unknown vendor"} · ${plugin.format} (double-click to add)`}
        >
          <button
            type="button"
            title={plugin.favorite ? "Remove from favorites" : "Add to favorites"}
            className={`palette__favorite ${
              plugin.favorite ? "palette__favorite--active" : "palette__favorite--idle"
            }`}
            onClick={(e) => {
              e.stopPropagation();
              void setPluginFavorite(plugin.id, !plugin.favorite);
            }}
          >
            {plugin.favorite ? "★" : "☆"}
          </button>
          <span className="truncate-fill palette__entry-label">{plugin.name}</span>
          <span className="palette__entry-tag">{plugin.format}</span>
          <DisclosureButton
            open={presetsOpen}
            onClick={() => setPresetsOpen((o) => !o)}
            title={presetsOpen ? "Hide presets" : "Show presets"}
          />
        </div>
      </div>
      {presetsOpen && <PresetList groupKey={plugin.id} isPlugin={true} kindForDrag="plugin" />}
    </div>
  );
}

const UNKNOWN_VENDOR = "Unknown vendor";
// Prefix avoids clashing with node category names.
const vendorKey = (vendor: string) => `plugin-vendor:${vendor}`;

// Vendors A to Z, unknown last.
function groupByVendor(plugins: AvailablePluginDescriptor[]) {
  const groups = new Map<string, AvailablePluginDescriptor[]>();
  for (const p of plugins) {
    const vendor = p.vendor?.trim() || UNKNOWN_VENDOR;
    const list = groups.get(vendor);
    if (list) list.push(p);
    else groups.set(vendor, [p]);
  }
  return [...groups.entries()]
    .sort(([a], [b]) => {
      if (a === UNKNOWN_VENDOR) return 1;
      if (b === UNKNOWN_VENDOR) return -1;
      return a.localeCompare(b, undefined, { sensitivity: "base" });
    })
    .map(([vendor, list]) => ({ key: vendorKey(vendor), label: vendor, plugins: list }));
}

// Favorites lead, and also stay under their vendor.
const FAVORITES_KEY = "plugin-favorites";
export function pluginSections(plugins: AvailablePluginDescriptor[]) {
  const favorites = plugins.filter((p) => p.favorite);
  const vendors = groupByVendor(plugins);
  return favorites.length > 0 ? [{ key: FAVORITES_KEY, label: "Favorites", plugins: favorites }, ...vendors] : vendors;
}

// Refetched on mount, in case the sweep finished.
function PluginsTab({
  query,
  collapsed,
  onToggleCategory,
}: {
  query: string;
  collapsed: ReadonlySet<string>;
  onToggleCategory: (name: string) => void;
}) {
  const availablePlugins = useGraphStore((s) => s.availablePlugins);
  const scanning = useGraphStore((s) => s.scanning);
  const fetchAvailablePlugins = useGraphStore((s) => s.fetchAvailablePlugins);

  useEffect(() => {
    void fetchAvailablePlugins();
  }, [fetchAvailablePlugins]);

  const q = query.trim().toLowerCase();
  const filtered = availablePlugins.filter(
    (p) => !q || p.name.toLowerCase().includes(q) || (p.vendor ?? "").toLowerCase().includes(q)
  );

  return (
    <div className="palette__plugins-tab">
      {scanning && (
        <p className="palette__scanning-note">
          <span aria-hidden className="palette__scanning-dot" />
          Scanning…
        </p>
      )}
      {availablePlugins.length === 0 && (
        <p className="palette__empty-message">
          {scanning ? "Building catalogue…" : "No plugins found — add a folder in Settings."}
        </p>
      )}
      {availablePlugins.length > 0 && filtered.length === 0 && (
        <p className="palette__empty-message">No matches</p>
      )}
      {pluginSections(filtered).map(({ key, label, plugins }) => {
        const open = q !== "" || !collapsed.has(key);
        return (
          <div key={key} className="palette__category">
            <button
              type="button"
              className="palette__category-header"
              onClick={() => onToggleCategory(key)}
              aria-expanded={open}
            >
              <Chevron open={open} />
              <span className="palette__category-name">{label}</span>
              <span className="palette__category-count">{plugins.length}</span>
            </button>
            {open && (
              <div className="palette__category-list">
                {plugins.map((p) => (
                  <PluginEntry key={p.id} plugin={p} />
                ))}
              </div>
            )}
          </div>
        );
      })}
    </div>
  );
}

export function FolderIcon() {
  return (
    <svg viewBox="0 0 16 16" width="12" height="12" aria-hidden fill="none">
      <path
        d="M1.8 4.2 C1.8 3.6 2.2 3.2 2.8 3.2 H6 L7.4 4.8 H13.2 C13.8 4.8 14.2 5.2 14.2 5.8 V12 C14.2 12.6 13.8 13 13.2 13 H2.8 C2.2 13 1.8 12.6 1.8 12 Z"
        stroke="currentColor"
        strokeWidth="1.2"
        strokeLinejoin="round"
      />
    </svg>
  );
}

type Tab = "nodes" | "plugins" | "files";
const TABS: { id: Tab; label: string }[] = [
  { id: "nodes", label: "Nodes" },
  { id: "plugins", label: "Plugins" },
  { id: "files", label: "Files" },
];
const SEARCH_PLACEHOLDER: Record<Tab, string> = {
  nodes: "Search nodes…",
  plugins: "Search plugins…",
  files: "Search all files…",
};

export function Palette() {
  const [tab, setTab] = useState<Tab>("nodes");
  const [query, setQuery] = useState("");
  const [collapsed, setCollapsed] = useState<ReadonlySet<string>>(() => new Set());
  // Mounted on first visit, then kept hidden.
  const [filesVisited, setFilesVisited] = useState(false);
  const searchRef = useRef<HTMLInputElement>(null);

  function toggleCategory(name: string) {
    setCollapsed((prev) => {
      const next = new Set(prev);
      if (next.has(name)) next.delete(name);
      else next.add(name);
      return next;
    });
  }

  useEffect(() => {
    searchRef.current?.focus();
  }, [tab]);

  return (
    <aside className="palette">
      <div className="palette__tabs">
        {TABS.map((t) => (
          <button
            key={t.id}
            type="button"
            onClick={() => {
              setTab(t.id);
              setQuery("");
              if (t.id === "files") setFilesVisited(true);
            }}
            className={`tab palette__tab ${tab === t.id ? "tab--active" : ""}`}
          >
            {t.label}
          </button>
        ))}
      </div>
      <div className="palette__body">
        <div className="palette__search">
          <span className="palette__search-icon-wrap">
            <SearchIcon />
          </span>
          <input
            ref={searchRef}
            type="text"
            value={query}
            onChange={(e) => setQuery(e.target.value)}
            onKeyDown={(e) => {
              if (e.key !== "Escape") return;
              if (query !== "") setQuery("");
              else e.currentTarget.blur();
            }}
            placeholder={SEARCH_PLACEHOLDER[tab]}
            className="palette__search-input"
          />
          {query !== "" && (
            <button
              type="button"
              className="palette__search-clear"
              title="Clear search"
              aria-label="Clear search"
              onMouseDown={(e) => e.preventDefault()}
              onClick={() => {
                setQuery("");
                searchRef.current?.focus();
              }}
            >
              <ClearIcon />
            </button>
          )}
        </div>
        {tab === "nodes" && <NodesTab query={query} collapsed={collapsed} onToggleCategory={toggleCategory} />}
        {tab === "plugins" && <PluginsTab query={query} collapsed={collapsed} onToggleCategory={toggleCategory} />}
        {filesVisited && <FilesTab active={tab === "files"} query={tab === "files" ? query : ""} />}
      </div>
    </aside>
  );
}
