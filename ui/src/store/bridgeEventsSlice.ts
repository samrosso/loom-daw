// One subscription patching the store from C++ push events.

import * as bridge from "@/bridge";
import { liveStore, publish, type LiveRecordingTake } from "@/live/liveStore";
import { confirmDialog } from "@/ConfirmDialog";
import { nodePatchState } from "./flow";
import { announceProjectLoaded, projectViewReset } from "./filesSlice";
import { TAKE_ARM_KINDS, TAKE_ARM_PARAM_ID } from "./paramsSlice";
import type { StoreSet, StoreGet } from "./storeTypes";

let unsubscribeBridgeEvents: (() => void) | null = null;

const EDGE_CHANNELS = [
  "edgeLevels",
  "edgeRmsLevels",
  "edgeRmsLeft",
  "edgeRmsRight",
  "edgeMidiNotes",
  "edgeControlValues",
  "edgeDominantTone",
  "edgePeakLeft",
  "edgePeakRight",
  "edgeTruePeakLeft",
  "edgeTruePeakRight",
  "edgeClipCounts",
] as const;
type EdgeChannel = (typeof EDGE_CHANNELS)[number];

// One refetch per finished capture, not one per tick.
let resamplerStaleRefreshInFlight = false;

export interface BridgeEventsSlice {
  // Idempotent: effects may re-run under StrictMode.
  subscribeToBridgeEvents: () => void;
}

export const createBridgeEventsSlice = (set: StoreSet, get: StoreGet): BridgeEventsSlice => ({
  subscribeToBridgeEvents: () => {
    if (unsubscribeBridgeEvents) return;

    const offGuiState = bridge.onPluginGuiState(({ nodeId, visible }) => {
      set((s) => ({ pluginGuiOpen: { ...s.pluginGuiOpen, [nodeId]: visible } }));
    });

    // One set() per tick: each runs every selector.
    // The microtask runs after the whole tick batch.
    let pendingParamChanges: Map<number, Map<number, number>> | null = null;
    const flushParamChanges = () => {
      const pending = pendingParamChanges;
      pendingParamChanges = null;
      if (pending === null) return;
      set((s) => {
        // Keep unchanged objects, so echoes don't re-render.
        let anyChanged = false;
        const nodes = s.nodes.map((n) => {
          const changes = pending.get(Number(n.id));
          if (changes === undefined) return n;
          let nodeChanged = false;
          const params = n.data.params.map((p) => {
            const value = changes.get(p.id);
            if (value === undefined || Object.is(value, p.value)) return p;
            nodeChanged = true;
            return { ...p, value };
          });
          if (!nodeChanged) return n;
          anyChanged = true;
          return { ...n, data: { ...n.data, params } };
        });
        // Returning the state itself skips the notify.
        return anyChanged ? { nodes } : s;
      });
    };
    const offParamChanged = bridge.onParamChanged(({ nodeId, paramId, value }) => {
      if (pendingParamChanges === null) {
        pendingParamChanges = new Map();
        queueMicrotask(flushParamChanges);
      }
      let changes = pendingParamChanges.get(nodeId);
      if (changes === undefined) {
        changes = new Map();
        pendingParamChanges.set(nodeId, changes);
      }
      changes.set(paramId, value);
    });

    const offPluginCrashed = bridge.onPluginCrashed(({ nodeId, crashed }) => {
      set((s) => ({
        nodes: s.nodes.map((n) => (Number(n.id) !== nodeId ? n : { ...n, data: { ...n.data, crashed } })),
      }));
    });

    // Refetch the small catalogue on every scan tick.
    const offScanProgress = bridge.onPluginScanProgress(({ scanning }) => {
      set({ scanning });
      void get().fetchAvailablePlugins();
      if (!scanning) void get().fetchPluginScanIssues();
    });

    const offTransportPosition = bridge.onTransportPosition(({ ppqPosition, timeInSeconds }) => {
      publish("transport", { ppqPosition, elapsedSeconds: timeInSeconds });
    });

    // Song end stops playback with no user action.
    // It also merged armed takes, so refetch those nodes.
    // A user Stop is patched by bridge.stop() instead.
    const offTransportState = bridge.onTransportState(({ isPlaying }) => {
      const wasPlaying = get().isPlaying;
      set({ isPlaying });
      if (!wasPlaying || isPlaying) return;
      const armedIds = get()
        .nodes.filter(
          (n) =>
            TAKE_ARM_KINDS.has(n.data.kind) &&
            (n.data.params.find((p) => p.id === TAKE_ARM_PARAM_ID)?.value ?? 0) >= 0.5
        )
        .map((n) => Number(n.id));
      for (const id of armedIds) {
        void bridge.getNodePatch(id).then((patch) => {
          if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
        });
      }
    });

    const offArrangementLive = bridge.onArrangementLive((e) => {
      set({
        arrangementLive: {
          detachedNodeIds: e.detachedNodeIds ?? [],
          detachedAutomation: e.detachedAutomation ?? [],
          currentSegment: e.currentSegment ?? {},
        },
      });
    });

    // Take points go to liveStore. Lanes go to React state.
    let recordingTakes: Record<string, LiveRecordingTake> = {};
    let lastRecordingCommits = -1;
    const offArrangementRecording = bridge.onArrangementRecording((e) => {
      const next: Record<string, LiveRecordingTake> = {};
      for (const t of e.takes ?? []) {
        const prev = recordingTakes[t.lane];
        const base: LiveRecordingTake =
          prev !== undefined && prev.id === t.id
            ? prev
            : { id: t.id, kind: t.kind, start: t.start, provisional: t.provisional, points: [], changes: [] };
        const grew = (t.points?.length ?? 0) > 0 || (t.changes?.length ?? 0) > 0 || base.provisional !== t.provisional;
        next[t.lane] = grew
          ? {
              ...base,
              provisional: t.provisional,
              points: t.points?.length ? base.points.concat(t.points) : base.points,
              changes: t.changes?.length ? base.changes.concat(t.changes) : base.changes,
            }
          : base;
      }
      recordingTakes = next;
      publish("recordingTakes", next);

      const lanes = Object.entries(next).map(([lane, t]) => ({ lane, kind: t.kind, provisional: t.provisional }));
      const s = get();
      if (JSON.stringify(lanes) !== JSON.stringify(s.recordingLanes)) set({ recordingLanes: lanes });
      if (e.armed !== s.recordArmed) set({ recordArmed: e.armed });
      if (e.notices?.length) set({ lastError: e.notices.join(" ") });
      if (e.commits !== lastRecordingCommits) {
        lastRecordingCommits = e.commits;
        void s.fetchArrangement();
      }
    });

    const offMeterUpdate = bridge.onMeterUpdate((m) => {
      // Deltas merge into the old snapshot. Full ticks replace it.
      type Snap = Partial<Record<number, number>>;
      const touched: Partial<Record<EdgeChannel, Snap>> = {};
      const open = (channel: EdgeChannel): Snap =>
        (touched[channel] ??= m.full ? {} : { ...liveStore.getChannel(channel) });

      const a = m.a;
      if (a) {
        const levels = open("edgeLevels");
        const rms = open("edgeRmsLevels");
        const rmsL = open("edgeRmsLeft");
        const rmsR = open("edgeRmsRight");
        const tone = open("edgeDominantTone");
        for (let i = 0; i < a.ids.length; i++) {
          const id = a.ids[i];
          levels[id] = a.level[i];
          rms[id] = a.rms[i];
          rmsL[id] = a.rmsL[i];
          rmsR[id] = a.rmsR[i];
          tone[id] = a.tone[i];
        }
      }

      const mid = m.m;
      if (mid) {
        const levels = open("edgeLevels");
        const notes = open("edgeMidiNotes");
        for (let i = 0; i < mid.ids.length; i++) {
          const id = mid.ids[i];
          levels[id] = mid.level[i];
          // -1 means no note was ever seen.
          if (mid.note[i] >= 0) notes[id] = mid.note[i];
        }
      }

      const c = m.c;
      if (c) {
        const values = open("edgeControlValues");
        for (let i = 0; i < c.ids.length; i++) values[c.ids[i]] = c.v[i];
      }

      const p = m.p;
      if (p) {
        const peakL = open("edgePeakLeft");
        const peakR = open("edgePeakRight");
        const tpL = open("edgeTruePeakLeft");
        const tpR = open("edgeTruePeakRight");
        const clips = open("edgeClipCounts");
        for (let i = 0; i < p.ids.length; i++) {
          const id = p.ids[i];
          peakL[id] = p.peakL[i];
          peakR[id] = p.peakR[i];
          tpL[id] = p.tpL[i];
          tpR[id] = p.tpR[i];
          clips[id] = p.clip[i];
        }
      }

      if (m.full) for (const channel of EDGE_CHANNELS) open(channel);
      for (const channel of Object.keys(touched) as EdgeChannel[]) publish(channel, touched[channel]!);
    });

    const offModulationUpdate = bridge.onModulationUpdate(({ values }) => {
      const next: Record<string, number> = {};
      for (let i = 0; i < values.length; i++) next[`${values[i].nodeId}:${values[i].paramId}`] = values[i].value;
      publish("modulatedValues", next);
    });

    const offLfoPhaseUpdate = bridge.onLfoPhaseUpdate(({ values }) => {
      publish("lfoPhases", Object.fromEntries(values.map((v) => [v.nodeId, v.phase])));
    });

    const offEnvelopePhaseUpdate = bridge.onEnvelopePhaseUpdate(({ values }) => {
      publish("envelopePhases", Object.fromEntries(values.map((v) => [v.nodeId, v.phase])));
    });

    const offCurveLfoPhaseUpdate = bridge.onCurveLfoPhaseUpdate(({ values }) => {
      publish("curveLfoPhases", Object.fromEntries(values.map((v) => [v.nodeId, v.phase])));
    });

    const offNoiseScopeUpdate = bridge.onNoiseScopeUpdate(({ values }) => {
      publish(
        "noiseScopes",
        Object.fromEntries(values.map(({ nodeId, ...scope }) => [nodeId, scope])),
      );
    });

    const offMidiSwitchUpdate = bridge.onMidiSwitchUpdate(({ states }) => {
      publish(
        "midiSwitchState",
        Object.fromEntries(states.map((s) => [s.nodeId, { activeInput: s.activeInput, pendingInput: s.pendingInput, live: s.live }])),
      );
    });

    const offAudioSwitchUpdate = bridge.onAudioSwitchUpdate(({ states }) => {
      publish(
        "audioSwitchState",
        Object.fromEntries(states.map((s) => [s.nodeId, { activeInput: s.activeInput, pendingInput: s.pendingInput, live: s.live }])),
      );
    });

    const offSamplerPlayback = bridge.onSamplerPlayback(({ positions }) => {
      publish("samplerPlayback", Object.fromEntries(positions.map((p) => [p.nodeId, p.position])));
    });

    const offSamplePreviewUpdate = bridge.onSamplePreviewUpdate((state) => {
      publish("samplePreview", { current: state });
    });

    const offAudioLoopPlayback = bridge.onAudioLoopPlayback(({ positions }) => {
      publish("audioLoopPlayback", Object.fromEntries(positions.map((p) => [p.nodeId, p.position])));
    });

    const offSequencerAnchorUpdate = bridge.onSequencerAnchorUpdate(({ values }) => {
      publish("sequencerAnchors", Object.fromEntries(values.map((v) => [v.nodeId, v.anchorPpq])));
      publish("sequencerSteps", Object.fromEntries(values.map((v) => [v.nodeId, v.step ?? -1])));
    });

    const offDrumKitUpdate = bridge.onDrumKitUpdate(({ values }) => {
      publish(
        "drumKitPads",
        Object.fromEntries(
          values.map((v) => [v.nodeId, { triggers: v.triggers, velocities: v.velocities, positions: v.positions }])
        )
      );
    });

    const offCompressorGainReductionUpdate = bridge.onCompressorGainReductionUpdate(({ values }) => {
      publish("compressorGainReduction", Object.fromEntries(values.map((v) => [v.nodeId, v.gainReductionDb])));
    });

    const offSaturationStateUpdate = bridge.onSaturationStateUpdate(({ values }) => {
      publish(
        "saturationStates",
        Object.fromEntries(
          values.map((v) => [
            v.nodeId,
            {
              inputPeak: v.inputPeak,
              outputPeak: v.outputPeak,
              shaperPeak: v.shaperPeak,
              autoGainDb: v.autoGainDb,
              latencySamples: v.latencySamples,
              latencyMs: v.latencyMs,
            },
          ]),
        ),
      );
    });

    // Only changed curves arrive, so merge rather than replace.
    const offSaturationCurveUpdate = bridge.onSaturationCurveUpdate(({ values }) => {
      publish("saturationCurves", {
        ...liveStore.getChannel("saturationCurves"),
        ...Object.fromEntries(values.map((v) => [v.nodeId, v.curve])),
      });
    });

    const offFilterSpectrumUpdate = bridge.onFilterSpectrumUpdate(({ values }) => {
      publish(
        "filterSpectra",
        Object.fromEntries(values.map((v) => [v.nodeId, { input: v.inputBands, output: v.outputBands }])),
      );
    });

    const offEqSpectrumUpdate = bridge.onEqSpectrumUpdate(({ values }) => {
      publish("eqSpectra", Object.fromEntries(values.map((v) => [v.nodeId, v.bands])));
    });

    const offVocoderBandUpdate = bridge.onVocoderBandUpdate(({ values }) => {
      publish("vocoderBands", Object.fromEntries(values.map((v) => [v.nodeId, v.bands])));
    });

    const offArpeggiatorStateUpdate = bridge.onArpeggiatorStateUpdate(({ values }) => {
      publish(
        "arpeggiatorStates",
        Object.fromEntries(values.map((v) => [v.nodeId, { pitches: v.pitches, step: v.step, octave: v.octave }])),
      );
    });

    const offChordStateUpdate = bridge.onChordStateUpdate(({ values }) => {
      publish("chordStates", Object.fromEntries(values.map(({ nodeId, ...state }) => [nodeId, state])));
    });

    const offMidiClockLed = bridge.onMidiClockLed(({ values }) => {
      publish("midiClockLeds", Object.fromEntries(values.map((v) => [v.nodeId, v.lit ? 1 : 0])));
    });

    const offMidiToControlUpdate = bridge.onMidiToControlUpdate(({ values }) => {
      publish("midiToControlValues", Object.fromEntries(values.map((v) => [v.nodeId, v.values])));
    });

    const offMidiNoteActivityUpdate = bridge.onMidiNoteActivityUpdate(({ values }) => {
      publish("midiNoteActivity", Object.fromEntries(values.map((v) => [v.nodeId, { seq: v.seq, events: v.events }])));
    });

    const offLooperStateUpdate = bridge.onLooperStateUpdate(({ values }) => {
      publish("looperStates", Object.fromEntries(values.map(({ nodeId, ...state }) => [nodeId, state])));
    });

    const offGranularStateUpdate = bridge.onGranularStateUpdate(({ values }) => {
      publish(
        "granularStates",
        Object.fromEntries(
          values.map((v) => [v.nodeId, { grains: v.grains, live: v.live, livePeaks: v.livePeaks ?? null }]),
        ),
      );
    });

    const offPitchTrackerStateUpdate = bridge.onPitchTrackerStateUpdate(({ values }) => {
      publish(
        "pitchTrackerStates",
        Object.fromEntries(
          values.map((v) => [
            v.nodeId,
            {
              note: v.note,
              confidence: v.confidence,
              level: v.level,
              sounding: v.sounding,
              fps: v.fps,
              seq: v.seq,
              pitches: v.pitches,
              notes: v.notes,
            },
          ]),
        ),
      );
    });

    const offEnvelopeFollowerUpdate = bridge.onEnvelopeFollowerUpdate(({ values }) => {
      publish(
        "envelopeFollowerStates",
        Object.fromEntries(
          values.map((v) => [v.nodeId, { fps: v.fps, seq: v.seq, input: v.input, output: v.output }]),
        ),
      );
    });

    const offStereoUtilityUpdate = bridge.onStereoUtilityUpdate(({ values }) => {
      publish(
        "stereoUtilityStates",
        Object.fromEntries(
          values.map((v) => [
            v.nodeId,
            { correlation: v.correlation, width: v.width, gonioX: v.gonioX, gonioY: v.gonioY },
          ]),
        ),
      );
    });

    const offMeterNodeUpdate = bridge.onMeterNodeUpdate(({ values }) => {
      publish(
        "meterNodeState",
        Object.fromEntries(
          values.map((v) => [
            v.nodeId,
            {
              peakLeft: v.peakL,
              peakRight: v.peakR,
              rmsLeft: v.rmsL,
              rmsRight: v.rmsR,
              truePeakLeft: v.truePeakL,
              truePeakRight: v.truePeakR,
              truePeakMax: v.truePeakMax,
              levelLeft: v.levelL,
              levelRight: v.levelR,
              clipCount: v.clipCount,
              lufsMomentary: v.lufsM,
              lufsShortTerm: v.lufsS,
              lufsIntegrated: v.lufsI,
              loudnessRange: v.lra,
              correlation: v.correlation,
              width: v.width,
              bands: v.bands,
              bandsSide: v.bandsSide,
              scopeMin: v.scopeMin,
              scopeMax: v.scopeMax,
              gonioX: v.gonioX,
              gonioY: v.gonioY,
            },
          ]),
        ),
      );
    });

    const offRecorderStateUpdate = bridge.onRecorderStateUpdate(({ states }) => {
      publish(
        "recorderStates",
        Object.fromEntries(
          states.map((s) => [
            s.nodeId,
            {
              armed: s.armed,
              recording: s.recording,
              elapsedSeconds: s.elapsedSeconds,
              peakLevel: s.peakLevel,
              rmsLevel: s.rmsLevel,
              waveformBucketCount: s.waveformBucketCount,
              waveformGeneration: s.waveformGeneration,
              waitingForBar: s.waitingForBar,
            },
          ]),
        ),
      );
      for (const s of states) void get().syncRecorderWaveform(s.nodeId, s.waveformBucketCount, s.waveformGeneration);
    });

    const offHardwareInputStateUpdate = bridge.onHardwareInputStateUpdate(({ states }) => {
      publish(
        "hardwareInputStates",
        Object.fromEntries(
          states.map((s) => [
            s.nodeId,
            { peakLevel: s.peakLevel, rmsLevel: s.rmsLevel, sourcePresent: s.sourcePresent },
          ]),
        ),
      );
    });

    const offMixerRecordStateUpdate = bridge.onMixerRecordStateUpdate(({ states }) => {
      publish(
        "mixerRecordStates",
        Object.fromEntries(
          states.map((s) => [
            s.nodeId,
            {
              recordingMask: s.recordingMask,
              waitingForBarMask: s.waitingForBarMask,
              muteWaitingMask: s.muteWaitingMask,
            },
          ]),
        ),
      );
    });

    const offMidiRecorderStateUpdate = bridge.onMidiRecorderStateUpdate(({ states }) => {
      publish(
        "midiRecorderStates",
        Object.fromEntries(
          states.map((s) => [
            s.nodeId,
            {
              armed: s.armed,
              recording: s.recording,
              elapsedSeconds: s.elapsedSeconds,
              capturedEventCount: s.capturedEventCount,
              overflowed: s.overflowed,
            },
          ]),
        ),
      );
    });

    const offResamplerStateUpdate = bridge.onResamplerStateUpdate(({ states }) => {
      publish(
        "resamplerStates",
        Object.fromEntries(
          states.map((s) => [
            s.nodeId,
            {
              armed: s.armed,
              capturing: s.capturing,
              elapsedBeats: s.elapsedBeats,
              limitBeats: s.limitBeats,
              peakLevel: s.peakLevel,
              rmsLevel: s.rmsLevel,
              overran: s.overran,
              waveformBucketCount: s.waveformBucketCount,
              waveformGeneration: s.waveformGeneration,
              waveformBucketsPerSegment: s.waveformBucketsPerSegment,
              sectionCount: s.sectionCount,
              selectedSection: s.selectedSection,
              playbackPosition: s.playbackPosition,
            },
          ]),
        ),
      );
      for (const s of states) void get().syncResamplerWaveform(s.nodeId, s.waveformBucketCount, s.waveformGeneration);

      // A finished capture appends sections with no request.
      // Comparing this push against the descriptor detects that.
      const nodesById = get().nodes;
      const staleIds = states
        .filter((s) => {
          const node = nodesById.find((n) => Number(n.id) === s.nodeId);
          if (!node || node.data.kind !== "resampler") return false;
          return (
            (node.data.resamplerSections?.length ?? 0) !== s.sectionCount ||
            (node.data.resamplerSelectedSection ?? -1) !== s.selectedSection
          );
        })
        .map((s) => s.nodeId);
      //
      // syncState() skips nodes, so fetch the node patch.
      // The in-flight flag stops a fetch every tick.
      if (staleIds.length > 0 && !resamplerStaleRefreshInFlight) {
        resamplerStaleRefreshInFlight = true;
        void Promise.all(staleIds.map((id) => bridge.getNodePatch(id)))
          .then((patches) => {
            for (const patch of patches) {
              if (patch) set((s) => nodePatchState(patch, s.nodes, s.edges));
            }
          })
          .finally(() => {
            resamplerStaleRefreshInFlight = false;
          });
      }
    });

    const offWindowMaximizeChanged = bridge.onWindowMaximizeChanged(({ maximized }) => {
      set({ isWindowMaximized: maximized });
    });

    const offMidiLearnState = bridge.onMidiLearnState((e) => {
      const previous = get().midiLearnState;
      // Resent about once a second. Skip equal objects.
      const same = (Object.keys(e) as Array<keyof typeof e>).every((k) => Object.is(previous[k], e[k]));
      if (same) return;
      const wasActive = previous.active;
      set({ midiLearnState: e });
      // Mappings only change when a session ends.
      if (wasActive && !e.active) void get().fetchMidiMappings();
    });

    const offMidiControllerUpdate = bridge.onMidiControllerUpdate(({ active }) => {
      set({ midiControllerActive: active });
    });

    // Keeps device options live across hot-plug.
    const offMidiDeviceUpdate = bridge.onMidiDeviceUpdate((options) => {
      set({ midiDeviceOptions: options });
    });

    // Double-click open: native already loaded the file.
    const offProjectOpened = bridge.onProjectOpened(({ ok, fileName }) => {
      if (!ok) {
        set({ lastError: `Could not open ${fileName} — the current project is unchanged.` });
        return;
      }
      set(projectViewReset());
      void get()
        .refresh()
        .then(announceProjectLoaded)
        .finally(() => void bridge.frontendReady());
      void get().fetchMidiMappings();
    });

    const offControlApiState = bridge.onControlApiState((state) => set({ controlApi: state }));

    // Coalesced natively to one event per tick.
    const offExternalChange = bridge.onExternalChange(({ commands }) => {
      void get().refresh();
      // Undo and redo can change mappings too.
      if (commands.some((c) => c === "undo" || c === "redo" || c.toLowerCase().includes("midi")))
        void get().fetchMidiMappings();
      if (commands.includes("setMetronomeEnabled")) void get().fetchMetronome();
      if (commands.includes("setVisualSettings")) void get().fetchVisualSettings();
      if (commands.includes("setGeneralSettings")) void get().fetchGeneralSettings();
    });

    const offProjectOpenRequest = bridge.onProjectOpenRequest(({ fileName }) => {
      void confirmDialog({
        title: `Open ${fileName}?`,
        message: "Any unsaved changes will be lost.",
        confirmLabel: "Open",
        danger: true,
      }).then((accepted) => bridge.resolvePendingProjectOpen(accepted));
    });

    unsubscribeBridgeEvents = () => {
      offGuiState();
      offParamChanged();
      offPluginCrashed();
      offScanProgress();
      offTransportPosition();
      offTransportState();
      offArrangementLive();
      offArrangementRecording();
      offMeterUpdate();
      offModulationUpdate();
      offLfoPhaseUpdate();
      offEnvelopePhaseUpdate();
      offCurveLfoPhaseUpdate();
      offNoiseScopeUpdate();
      offMidiSwitchUpdate();
      offAudioSwitchUpdate();
      offSamplerPlayback();
      offSamplePreviewUpdate();
      offAudioLoopPlayback();
      offSequencerAnchorUpdate();
      offDrumKitUpdate();
      offCompressorGainReductionUpdate();
      offSaturationStateUpdate();
      offSaturationCurveUpdate();
      offFilterSpectrumUpdate();
      offEqSpectrumUpdate();
      offVocoderBandUpdate();
      offArpeggiatorStateUpdate();
      offChordStateUpdate();
      offMidiClockLed();
      offMidiToControlUpdate();
      offMidiNoteActivityUpdate();
      offLooperStateUpdate();
      offGranularStateUpdate();
      offPitchTrackerStateUpdate();
      offEnvelopeFollowerUpdate();
      offStereoUtilityUpdate();
      offMeterNodeUpdate();
      offRecorderStateUpdate();
      offHardwareInputStateUpdate();
      offMixerRecordStateUpdate();
      offMidiRecorderStateUpdate();
      offResamplerStateUpdate();
      offWindowMaximizeChanged();
      offMidiLearnState();
      offMidiControllerUpdate();
      offMidiDeviceUpdate();
      offProjectOpened();
      offProjectOpenRequest();
      offControlApiState();
      offExternalChange();
    };
  },
});
