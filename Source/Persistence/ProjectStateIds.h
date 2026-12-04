#pragma once

#include <juce_data_structures/juce_data_structures.h>

// ValueTree type/property identifiers for the project file and undo tree.
// Shared by ProjectState and every node kind's saveState/loadState hook
// (Source/Nodes/NodeKindTraits.h).

namespace loom
{

namespace VT
{
    inline const juce::Identifier Root { "LoomProject" };

    inline const juce::Identifier Node { "Node" };
    inline const juce::Identifier Edge { "Edge" };

    inline const juce::Identifier id { "id" };
    inline const juce::Identifier kind { "kind" };
    inline const juce::Identifier x { "x" };
    inline const juce::Identifier y { "y" };
    inline const juce::Identifier pluginId { "pluginId" };
    inline const juce::Identifier pluginFormat { "pluginFormat" };
    inline const juce::Identifier pluginName { "pluginName" };
    inline const juce::Identifier pluginVendor { "pluginVendor" };
    inline const juce::Identifier pluginState { "pluginState" };
    inline const juce::Identifier pluginSandboxed { "pluginSandboxed" };
    inline const juce::Identifier audioThreadOnly { "audioThreadOnly" };

    // Subgraph freeze (NodeDescriptor::frozenBy and the freeze* fields).
    inline const juce::Identifier frozenBy { "frozenBy" };
    inline const juce::Identifier freezeFile { "freezeFile" };
    inline const juce::Identifier freezeStartBeats { "freezeStartBeats" };
    inline const juce::Identifier freezeLengthBeats { "freezeLengthBeats" };
    inline const juce::Identifier freezeStartBar { "freezeStartBar" };
    inline const juce::Identifier freezeBars { "freezeBars" };

    inline const juce::Identifier Port { "Port" };
    inline const juce::Identifier Param { "Param" };

    inline const juce::Identifier portId { "portId" };
    inline const juce::Identifier portName { "portName" };
    inline const juce::Identifier portKind { "portKind" };
    inline const juce::Identifier portDirection { "portDirection" };
    inline const juce::Identifier portChannels { "portChannels" };

    inline const juce::Identifier paramId { "paramId" };
    inline const juce::Identifier paramName { "paramName" };
    inline const juce::Identifier paramDefault { "paramDefault" };
    inline const juce::Identifier paramReset { "paramReset" };   // ParamDescriptor::resetValue — knob double-click-to-reset
    inline const juce::Identifier paramRangeStart { "paramRangeStart" };
    inline const juce::Identifier paramRangeEnd { "paramRangeEnd" };
    inline const juce::Identifier paramExposed { "paramExposed" };

    // Modulation system
    inline const juce::Identifier paramMappedControlPort { "paramMappedControlPort" };
    inline const juce::Identifier paramStepped { "paramStepped" };
    inline const juce::Identifier edgeAmount { "edgeAmount" };
    inline const juce::Identifier edgeUnipolar { "edgeUnipolar" };

    // Node grouping — a member's param exposed onto its parent Group's own
    // knob strip (see GraphModel::setGroupParamExposed).
    inline const juce::Identifier paramExposedToGroup { "paramExposedToGroup" };
    inline const juce::Identifier paramGroupExposedFromNode { "paramGroupExposedFromNode" };
    inline const juce::Identifier paramGroupExposedFromParam { "paramGroupExposedFromParam" };

    inline const juce::Identifier edgeId { "edgeId" };
    inline const juce::Identifier fromNode { "fromNode" };
    inline const juce::Identifier fromPort { "fromPort" };
    inline const juce::Identifier toNode { "toNode" };
    inline const juce::Identifier toPort { "toPort" };

    // M-MIDI.6
    inline const juce::Identifier MidiMapping { "MidiMapping" };
    inline const juce::Identifier midiMappingId { "midiMappingId" };
    inline const juce::Identifier midiMappingDevice { "midiMappingDevice" };
    inline const juce::Identifier midiMappingChannel { "midiMappingChannel" };
    inline const juce::Identifier midiMappingMessageType { "midiMappingMessageType" };
    inline const juce::Identifier midiMappingNumber { "midiMappingNumber" };
    inline const juce::Identifier midiMappingTargetNode { "midiMappingTargetNode" };
    inline const juce::Identifier midiMappingTargetParam { "midiMappingTargetParam" };
    // Post-M-MIDI.11 addition
    inline const juce::Identifier midiMappingTargetKind { "midiMappingTargetKind" };
    inline const juce::Identifier midiMappingTargetPort { "midiMappingTargetPort" };
    inline const juce::Identifier midiMappingAmount { "midiMappingAmount" };
    inline const juce::Identifier midiMappingUnipolar { "midiMappingUnipolar" };
    inline const juce::Identifier midiMappingTakeoverMode { "midiMappingTakeoverMode" };
    inline const juce::Identifier midiMappingRelative { "midiMappingRelative" };
    inline const juce::Identifier midiMappingMomentary { "midiMappingMomentary" };

    // Arrangement panel
    inline const juce::Identifier Arrangement { "Arrangement" };
    // Arrangement panel. Projects saved before clips replaced sections
    // used Section/Occurrence children; those are ignored on load.
    inline const juce::Identifier ArrMarker { "Marker" };
    inline const juce::Identifier ArrClip { "Clip" };
    inline const juce::Identifier ArrLane { "ArrLane" };
    inline const juce::Identifier arrLoopEnabled { "loopEnabled" };
    inline const juce::Identifier arrLoopStart { "loopStart" };
    inline const juce::Identifier arrLoopEnd { "loopEnd" };
    inline const juce::Identifier arrSnap { "snap" };
    inline const juce::Identifier arrSongEnd { "songEnd" };
    // A root property, see ProjectState::setArrangementLive.
    inline const juce::Identifier arrangementLive { "arrangementLive" };
    inline const juce::Identifier arrNextId { "nextId" };
    inline const juce::Identifier arrId { "id" };
    inline const juce::Identifier arrName { "name" };
    inline const juce::Identifier arrColour { "colour" };
    inline const juce::Identifier arrStart { "start" };
    inline const juce::Identifier arrLength { "length" };
    inline const juce::Identifier arrNodeId { "nodeId" };
    inline const juce::Identifier arrKind { "kind" };
    inline const juce::Identifier arrPort { "port" };
    // Arrangement automation lanes. A lane saved before them has no
    // laneKind and reads back as a switch lane.
    inline const juce::Identifier ArrPoint { "Point" };
    inline const juce::Identifier arrLaneKind { "laneKind" };
    inline const juce::Identifier arrParamId { "paramId" };
    inline const juce::Identifier arrOffset { "offset" };
    inline const juce::Identifier arrValue { "value" };
    inline const juce::Identifier arrTension { "tension" };
    // Tempo lane and time signature changes. Absent on older projects:
    // no tempo points, 4/4 throughout.
    inline const juce::Identifier ArrTempoPoint { "TempoPoint" };
    inline const juce::Identifier ArrMeter { "Meter" };
    inline const juce::Identifier arrBpm { "bpm" };
    inline const juce::Identifier arrRamp { "ramp" };
    inline const juce::Identifier arrBar { "bar" };
    inline const juce::Identifier arrNumerator { "numerator" };
    inline const juce::Identifier arrDenominator { "denominator" };
    inline const juce::Identifier arrBeatsPerBar { "beatsPerBar" };
    inline const juce::Identifier arrBeatUnit { "beatUnit" };
    inline const juce::Identifier arrTempoLaneShown { "tempoLaneShown" };
    inline const juce::Identifier arrMeterRowShown { "meterRowShown" };
    // Arrangement lane height and collapse. Absent on older projects:
    // default height, expanded.
    inline const juce::Identifier arrLaneHeight { "laneHeight" };
    inline const juce::Identifier arrLaneCollapsed { "laneCollapsed" };
    // Arrangement lane color. Absent on older projects: the lane takes its
    // first clip's color, so it reads the same as before.
    inline const juce::Identifier arrLaneColour { "laneColour" };

    // M10
    inline const juce::Identifier MidiNote { "MidiNote" };
    inline const juce::Identifier notePitch { "notePitch" };
    inline const juce::Identifier noteStart { "noteStart" };
    inline const juce::Identifier noteLength { "noteLength" };
    inline const juce::Identifier noteVelocity { "noteVelocity" };
    inline const juce::Identifier noteChance { "noteChance" };
    inline const juce::Identifier noteRatchet { "noteRatchet" };
    inline const juce::Identifier noteCondition { "noteCondition" };
    inline const juce::Identifier noteLink { "noteLink" };
    inline const juce::Identifier noteId { "noteId" };
    // Piano Roll v2 lanes, see GraphTypes.h's PianoRollLane.
    inline const juce::Identifier PianoRollLaneVT { "PianoRollLane" };
    inline const juce::Identifier PianoRollLanePointVT { "LanePoint" };
    inline const juce::Identifier laneId { "laneId" };
    inline const juce::Identifier laneKind { "laneKind" };
    inline const juce::Identifier laneCc { "laneCc" };
    inline const juce::Identifier lanePointBeat { "beat" };
    inline const juce::Identifier lanePointValue { "value" };
    inline const juce::Identifier lanePointTension { "tension" };
    inline const juce::Identifier patternLength { "patternLength" };

    // Drum Kit pads, see GraphTypes.h's DrumPadDescriptor. One child per pad
    // that has a file or a name; a missing child loads as an empty pad.
    inline const juce::Identifier DrumPad { "DrumPad" };
    inline const juce::Identifier drumPadIndex { "index" };
    inline const juce::Identifier drumPadPath { "path" };
    inline const juce::Identifier drumPadName { "name" };
    inline const juce::Identifier tempo { "tempo" };

    // M10 polish
    inline const juce::Identifier samplePath { "samplePath" };
    inline const juce::Identifier sampleFileName { "sampleFileName" };

    // PianoInput — the selected hardware MIDI input device (identifier is the
    // sole persisted truth; name is display-only, see NodeDescriptor's own
    // comment).
    inline const juce::Identifier midiInputDeviceId { "midiInputDeviceId" };
    inline const juce::Identifier midiInputDeviceName { "midiInputDeviceName" };

    // MidiOutput: the selected hardware MIDI output device, same shape.
    inline const juce::Identifier midiOutputDeviceId { "midiOutputDeviceId" };
    inline const juce::Identifier midiOutputDeviceName { "midiOutputDeviceName" };

    // M11
    inline const juce::Identifier Bus { "Bus" };
    inline const juce::Identifier busIndex { "busIndex" };
    inline const juce::Identifier busName { "busName" };
    inline const juce::Identifier busDefaultChannels { "busDefaultChannels" };
    inline const juce::Identifier busEnabled { "busEnabled" };

    // Node grouping
    inline const juce::Identifier parentGroupId { "parentGroupId" };
    inline const juce::Identifier groupName { "groupName" };

    // Any node kind — the context menu's own "Color" background accent.
    inline const juce::Identifier nodeColor { "nodeColor" };

    // Any node kind - the editor panel's own view state, see
    // NodeDescriptor::editorView.
    inline const juce::Identifier editorView { "editorView" };

    // MidiSwitch
    inline const juce::Identifier midiSwitchGridNumerator { "midiSwitchGridNumerator" };
    inline const juce::Identifier midiSwitchGridDenominator { "midiSwitchGridDenominator" };
    inline const juce::Identifier midiSwitchActiveInput { "midiSwitchActiveInput" };
    inline const juce::Identifier midiSwitchQueuedInput { "midiSwitchQueuedInput" };
    inline const juce::Identifier MidiSwitchRotationStepVT { "MidiSwitchRotationStep" };
    inline const juce::Identifier rotationStepInputPort { "rotationStepInputPort" };
    // Read only, to migrate steps saved before free lengths: whole Grid units.
    inline const juce::Identifier rotationStepLengthBars { "rotationStepLengthBars" };
    inline const juce::Identifier rotationStepLengthBeats { "rotationStepLengthBeats" };
    inline const juce::Identifier MidiSwitchInputWeightVT { "MidiSwitchInputWeight" };
    inline const juce::Identifier weightInputPort { "weightInputPort" };
    inline const juce::Identifier weightValue { "weightValue" };

    // AudioSwitch — same shape as MidiSwitch just above, distinct element-
    // type identifiers (AudioSwitchRotationStepVT/AudioSwitchInputWeightVT)
    // for ValueTree-identifier hygiene, reusing the same leaf property-name
    // identifiers (rotationStepInputPort/rotationStepLengthBars/
    // weightInputPort/weightValue) since only the element TYPE needs to be
    // distinct, not every leaf property name.
    inline const juce::Identifier audioSwitchGridNumerator { "audioSwitchGridNumerator" };
    inline const juce::Identifier audioSwitchGridDenominator { "audioSwitchGridDenominator" };
    inline const juce::Identifier audioSwitchActiveInput { "audioSwitchActiveInput" };
    inline const juce::Identifier audioSwitchQueuedInput { "audioSwitchQueuedInput" };
    inline const juce::Identifier AudioSwitchRotationStepVT { "AudioSwitchRotationStep" };
    inline const juce::Identifier AudioSwitchInputWeightVT { "AudioSwitchInputWeight" };

    // CurveLfo
    inline const juce::Identifier CurvePoint { "CurvePoint" };
    inline const juce::Identifier curvePointX { "curvePointX" };
    inline const juce::Identifier curvePointY { "curvePointY" };
    // Legacy: the quadratic-Bezier bend, read only, converted on load.
    inline const juce::Identifier curvePointCurve { "curvePointCurve" };
    // The automation-lane exponential tension, see CurveLfoProcessor.h's
    // "tension-bend shape" DESIGN NOTE.
    inline const juce::Identifier curvePointTension { "curvePointTension" };

    // Oscillator — Waveform::Custom's drawn shape. A distinct element TYPE
    // (OscWavePoint) so the XML stays unambiguous even though it reuses
    // CurvePoint's own leaf property names — same identifier-hygiene
    // precedent AudioSwitchRotationStepVT already sets for reusing MidiSwitch's.
    inline const juce::Identifier OscWavePoint { "OscWavePoint" };

    // AudioLoop — nested: one AudioLoopTrack child per track (array order ==
    // track identity, see AudioLoopTrackDescriptor's own comment), each
    // holding its own AudioLoopClip children.
    inline const juce::Identifier audioLoopLength { "audioLoopLength" };
    inline const juce::Identifier AudioLoopTrack { "AudioLoopTrack" };
    inline const juce::Identifier AudioLoopClip { "AudioLoopClip" };
    inline const juce::Identifier clipSamplePath { "clipSamplePath" };
    inline const juce::Identifier clipStartBeat { "clipStartBeat" };
    inline const juce::Identifier clipLengthBeats { "clipLengthBeats" };
    inline const juce::Identifier clipSourceOffsetSeconds { "clipSourceOffsetSeconds" };
    inline const juce::Identifier clipStretchMode { "clipStretchMode" };
    inline const juce::Identifier clipStretchBpm { "clipStretchBpm" };
    inline const juce::Identifier clipReversed { "clipReversed" };
    // AudioLoop editor Tier 1 (gain/fade/mute, per-track mute/solo) - see
    // AudioLoopClipDescriptor/AudioLoopTrackDescriptor's own comments
    // (GraphTypes.h).
    inline const juce::Identifier clipGainDb { "clipGainDb" };
    inline const juce::Identifier clipFadeInBeats { "clipFadeInBeats" };
    inline const juce::Identifier clipFadeInCurve { "clipFadeInCurve" };
    inline const juce::Identifier clipFadeOutBeats { "clipFadeOutBeats" };
    inline const juce::Identifier clipFadeOutCurve { "clipFadeOutCurve" };
    inline const juce::Identifier clipMuted { "clipMuted" };
    inline const juce::Identifier clipPitchSemitones { "clipPitchSemitones" };
    inline const juce::Identifier trackMuted { "trackMuted" };
    inline const juce::Identifier trackSoloed { "trackSoloed" };
    // Display only: names and colours, empty when left at the default.
    inline const juce::Identifier clipName { "clipName" };
    inline const juce::Identifier clipColour { "clipColour" };
    inline const juce::Identifier trackName { "trackName" };
    inline const juce::Identifier trackColour { "trackColour" };

    // Button Macro
    inline const juce::Identifier ButtonMacroButtonVT { "ButtonMacroButton" };
    inline const juce::Identifier buttonMacroButtonId { "buttonMacroButtonId" };
    inline const juce::Identifier buttonMacroButtonName { "buttonMacroButtonName" };

    // Overview panel
    inline const juce::Identifier inOverview { "inOverview" };
    inline const juce::Identifier overviewX { "ovx" };
    inline const juce::Identifier overviewY { "ovy" };

    // Tunnel In/Out
    inline const juce::Identifier tunnelChannel { "tunnelChannel" };

    // Note
    inline const juce::Identifier noteText { "noteText" };
    inline const juce::Identifier noteFontSize { "noteFontSize" };
    inline const juce::Identifier noteColor { "noteColor" };
    inline const juce::Identifier noteWidth { "noteWidth" };
    inline const juce::Identifier noteHeight { "noteHeight" };

    // Meter
    inline const juce::Identifier meterWidth { "meterWidth" };
    inline const juce::Identifier meterHeight { "meterHeight" };

    // PianoRoll box size and note grid scroll
    inline const juce::Identifier pianoRollWidth { "pianoRollWidth" };
    inline const juce::Identifier pianoRollHeight { "pianoRollHeight" };
    inline const juce::Identifier pianoRollScrollX { "pianoRollScrollX" };
    inline const juce::Identifier pianoRollScrollY { "pianoRollScrollY" };

    // Resampler node design — one ResamplerSection child per recorded take,
    // array order == recording order (see ResamplerSection's own comment
    // for why only samplePath is the persisted truth for the audio itself).
    inline const juce::Identifier resamplerSelectedSection { "resamplerSelectedSection" };
    inline const juce::Identifier ResamplerSectionVT { "ResamplerSection" };
    inline const juce::Identifier resamplerSectionName { "resamplerSectionName" };
    inline const juce::Identifier resamplerSectionSamplePath { "resamplerSectionSamplePath" };
    inline const juce::Identifier resamplerSectionStartSeconds { "resamplerSectionStartSeconds" };
    inline const juce::Identifier resamplerSectionLengthBeats { "resamplerSectionLengthBeats" };
    inline const juce::Identifier resamplerSectionNominalLengthBeats { "resamplerSectionNominalLengthBeats" };
    inline const juce::Identifier resamplerSectionSourceBpm { "resamplerSectionSourceBpm" };
    inline const juce::Identifier resamplerSectionDurationSeconds { "resamplerSectionDurationSeconds" };
    inline const juce::Identifier resamplerSectionPreRollSeconds { "resamplerSectionPreRollSeconds" };
} // namespace VT

} // namespace loom
