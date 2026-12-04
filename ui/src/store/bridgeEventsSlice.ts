// Push events from C++: one subscription that patches the store as
// graph deltas, param changes and live state arrive.

import * as bridge from "@/bridge";
import { liveStore, publish, type LiveRecordingTake } from "@/live/liveStore";
import { confirmDialog } from "@/ConfirmDialog";
import { nodePatchState } from "./flow";
import { TAKE_ARM_KINDS, TAKE_ARM_PARAM_ID } from "./paramsSlice";
import type { StoreSet, StoreGet } from "./storeTypes";

let unsubscribeBridgeEvents: (() => void) | null = null;

// Guards the resampler-state-update listener's own stale-descriptor refetch,
// so a capture finalizing off ProjectController's tick costs ONE
// getGraphState() rather than one per 30Hz push until it lands. Module scope,
// same as refreshRequestId above: it guards a single listener rather than any
// per-node state, and must never participate in React re-rendering.
let resamplerStaleRefreshInFlight = false;

export interface BridgeEventsSlice {
  // Wires up bridge.onPluginGuiState/onParamChanged exactly once — see the
  // DESIGN NOTE above this interface. Idempotent; safe to call from a
  // component effect that may re-run (e.g. React StrictMode's double-invoke).
  subscribeToBridgeEvents: () => void;
}

export const createBridgeEventsSlice = (set: StoreSet, get: StoreGet): BridgeEventsSlice => ({
  subscribeToBridgeEvents: () => {
    if (unsubscribeBridgeEvents) return;

    const offGuiState = bridge.onPluginGuiState(({ nodeId, visible }) => {
      set((s) => ({ pluginGuiOpen: { ...s.pluginGuiOpen, [nodeId]: visible } }));
    });

    // One set() per tick, not one per changed param. A preset switch in a
    // plugin's own editor moves every exposed param at once, and each set()
    // runs every selector in the app. The microtask lands after the whole
    // tick-batch has been delivered.
    let pendingParamChanges: Map<number, Map<number, number>> | null = null;
    const flushParamChanges = () => {
      const pending = pendingParamChanges;
      pendingParamChanges = null;
      if (pending === null) return;
      set((s) => {
        // Only nodes whose value really moved get a new object, and the
        // array is kept when none did: an echo of a value the store already
        // holds (a knob's own drag, say) must not re-render the canvas.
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
        // Returning the state itself makes zustand skip the notify entirely.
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

    // §8, M10 polish: the background folder sweep's live progress — see
    // PluginDirectoryScanner's class comment. Refetches the catalogue on
    // every tick rather than trying to merge `found` incrementally here;
    // the list is small (installed plugin counts are in the tens, not
    // thousands) and this keeps the store from needing its own copy of the
    // backend's "found so far" accumulation logic.
    const offScanProgress = bridge.onPluginScanProgress(({ scanning }) => {
      set({ scanning });
      void get().fetchAvailablePlugins();
    });

    const offTransportPosition = bridge.onTransportPosition(({ ppqPosition, timeInSeconds }) => {
      publish("transport", { ppqPosition, elapsedSeconds: timeInSeconds });
    });

    // Arrangement panel: the end of the song stopped playback on the audio
    // thread, so no user action exists to trigger the usual refetch.
    // That stop also merged every armed Piano Roll or MIDI Recorder take
    // into its notes, so fetch those nodes back. A user Stop clears
    // isPlaying first and gets its patch from bridge.stop() instead.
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

    // Automation record: accumulate each open take's new points into
    // liveStore (the timeline overlay and knob dots read them there), keep
    // the rarely-changing lane list and armed flag in React state, refetch
    // the arrangement after each commit, toast any notice.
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
      // One pass over the parallel arrays, not twelve Object.fromEntries
      // passes over an array of per-edge objects. This runs 30 times a second
      // on the WebView's renderer main thread, which a CDP trace found
      // saturated at 100% on a 50-node project - see Source/App/
      // PushEventBatch.h. Twelve liveStore channels out the other side.
      const edgeLevels: Record<number, number> = {};
      const edgeRmsLevels: Record<number, number> = {};
      const edgeRmsLeft: Record<number, number> = {};
      const edgeRmsRight: Record<number, number> = {};
      const edgeMidiNotes: Record<number, number> = {};
      const edgeControlValues: Record<number, number> = {};
      const edgeDominantTone: Record<number, number> = {};
      const edgePeakLeft: Record<number, number> = {};
      const edgePeakRight: Record<number, number> = {};
      const edgeTruePeakLeft: Record<number, number> = {};
      const edgeTruePeakRight: Record<number, number> = {};
      const edgeClipCounts: Record<number, number> = {};

      for (let i = 0; i < m.ids.length; i++) {
        const id = m.ids[i];
        edgeLevels[id] = m.level[i];
        edgeRmsLevels[id] = m.rms[i];
        edgeRmsLeft[id] = m.rmsL[i];
        edgeRmsRight[id] = m.rmsR[i];
        edgeControlValues[id] = m.ctl[i];
        edgeDominantTone[id] = m.tone[i];
        edgePeakLeft[id] = m.peakL[i];
        edgePeakRight[id] = m.peakR[i];
        edgeTruePeakLeft[id] = m.tpL[i];
        edgeTruePeakRight[id] = m.tpR[i];
        edgeClipCounts[id] = m.clip[i];
        // -1 means this edge has never seen a note on. Absent from the slice
        // entirely, matching what the old `note?` omission produced.
        if (m.note[i] >= 0) edgeMidiNotes[id] = m.note[i];
      }

      publish("edgeLevels", edgeLevels);
      publish("edgeRmsLevels", edgeRmsLevels);
      publish("edgeRmsLeft", edgeRmsLeft);
      publish("edgeRmsRight", edgeRmsRight);
      publish("edgeMidiNotes", edgeMidiNotes);
      publish("edgeControlValues", edgeControlValues);
      publish("edgeDominantTone", edgeDominantTone);
      publish("edgePeakLeft", edgePeakLeft);
      publish("edgePeakRight", edgePeakRight);
      publish("edgeTruePeakLeft", edgeTruePeakLeft);
      publish("edgeTruePeakRight", edgeTruePeakRight);
      publish("edgeClipCounts", edgeClipCounts);
    });

    const offModulationUpdate = bridge.onModulationUpdate(({ values }) => {
      publish("modulatedValues", Object.fromEntries(values.map((v) => [`${v.nodeId}:${v.paramId}`, v.value])));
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

    // Curves arrive only when one changed, so a node absent from a push
    // keeps its last curve: merged into the channel, never replaced.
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

      // A capture finalizing is the one thing that appends to a node's
      // resamplerSections WITHOUT any frontend call having asked for it:
      // ProjectController::drainResamplerCaptures runs off its own tick, so
      // unlike setResamplerSection/deleteResamplerSection/rename (which each
      // refetch on success) there is no request here to hang a refetch off.
      // Without this, a freshly recorded take stays invisible until some
      // unrelated action happens to refetch the graph. This push already
      // carries the authoritative sectionCount/selectedSection, so comparing
      // them against the descriptor we're currently rendering detects exactly
      // that case, and nothing else — a match costs one comparison per node
      // per tick and refetches nothing.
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
      // It has to refetch the stale node's descriptor: syncState() re-reads
      // four scalars and never touches nodes/edges, so calling it here
      // detected the stale descriptor correctly and then did nothing
      // whatsoever about it. That is what made stopping the transport to end
      // a capture leave the node's section strip empty - the take was on
      // disk, in the descriptor, and in the project; only the canvas never
      // heard about it. getNodePatch fetches just that node, not the whole
      // graph a refresh() would walk.
      //
      // Guarded by an in-flight flag: at 30Hz a single stale capture would
      // otherwise fire a fetch on every tick until the first one landed. One
      // at a time is enough - if it somehow doesn't resolve the staleness,
      // the next tick re-detects it and tries again.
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
      // The backend re-sends this about once a second even when nothing
      // changed; replacing it with an equal object would re-run every
      // selector on it (and re-render MidiPanel) for no reason.
      const same = (Object.keys(e) as Array<keyof typeof e>).every((k) => Object.is(previous[k], e[k]));
      if (same) return;
      const wasActive = previous.active;
      set({ midiLearnState: e });
      // Refetch right after a session ends (captured, cancelled, or timed
      // out) rather than on every tick — mappings only ever change at that
      // exact transition.
      if (wasActive && !e.active) void get().fetchMidiMappings();
    });

    const offMidiControllerUpdate = bridge.onMidiControllerUpdate(({ active }) => {
      set({ midiControllerActive: active });
    });

    // M-MIDI.11: keeps midiDeviceOptions live across a hot-plug even when
    // Settings/the MIDI panel never called fetchMidiDeviceOptions itself —
    // same store slice either way, so every existing reader (MidiTab) picks
    // this up with no changes of its own.
    const offMidiDeviceUpdate = bridge.onMidiDeviceUpdate((options) => {
      set({ midiDeviceOptions: options });
    });

    // Double-click-to-open (Source/App/FileAssociation.h): the native side
    // already loaded the file, so this is loadProject()'s post-load half.
    const offProjectOpened = bridge.onProjectOpened(({ ok, fileName }) => {
      if (!ok) {
        set({ lastError: `Could not open ${fileName} — the current project is unchanged.` });
        return;
      }
      void get().refresh().finally(() => void bridge.frontendReady());
      void get().fetchMidiMappings();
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
    };
  },
});
