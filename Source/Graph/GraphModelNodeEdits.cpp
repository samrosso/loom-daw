// Kind-specific content and display state: patterns, curves, samples,
// devices, plugin buses, names, colors and Note/Meter/Piano Roll sizes.

#include "GraphModelInternal.h"
#include "../Nodes/NodeKindTraits.h"
#include "../Nodes/CurveLfoProcessor.h"
#include "../Nodes/DrumKitLayout.h"
#include "../Nodes/DrumPatternProcessor.h"
#include "../Nodes/SaturationProcessor.h"
#include "../Nodes/ParameterizedNode.h"
#include "../Nodes/PianoRollProcessor.h"
#include "../Nodes/ResamplerProcessor.h"
#include "../Nodes/OscillatorProcessor.h"
#include "../Nodes/SequencerProcessor.h"

#include <array>

namespace loom
{
using namespace graphmodel_detail;


void GraphModel::setPianoRollPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    lengthBeats = juce::jmax (0.0625, lengthBeats);
    it->second.midiNotes = notes;
    it->second.patternLengthBeats = lengthBeats;

    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
        if (auto* pianoRoll = dynamic_cast<PianoRollProcessor*> (node->getProcessor()))
            pianoRoll->setPattern (notes, lengthBeats);
}

bool GraphModel::setPianoRollLanes (NodeId id, std::vector<PianoRollLane> lanes)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::PianoRoll)
        return false;

    auto& desc = it->second;
    desc.pianoRollLanes = std::move (lanes);

    // One violet Control Out per mod lane. Every other port stays as it is;
    // a mod lane's port keeps its id (portIdForPianoRollLane), so its edges
    // survive a curve edit, and setNodePorts drops the edges of a lane
    // that went away.
    std::vector<PortDescriptor> ports;
    for (const auto& p : desc.ports)
        if (! (p.kind == PortKind::Control && p.direction == PortDirection::Out && p.id > portIdForPianoRollLane (0)
               && p.id <= portIdForPianoRollLane (maxPianoRollLanes)))
            ports.push_back (p);
    int modIndex = 0;
    for (const auto& lane : desc.pianoRollLanes)
        if (lane.kind == PianoRollLaneKind::Mod)
            ports.push_back ({ portIdForPianoRollLane (lane.id), "Mod " + juce::String (++modIndex), PortKind::Control,
                               PortDirection::Out, 0, false, 0.0f, 1.0f });

    const auto samePort = [] (const PortDescriptor& a, const PortDescriptor& b)
    {
        return a.id == b.id && a.name == b.name && a.kind == b.kind && a.direction == b.direction;
    };
    const bool portsChanged = ! std::equal (ports.begin(), ports.end(), desc.ports.begin(), desc.ports.end(), samePort);
    if (portsChanged)
        setNodePorts (id, ports, desc.pluginInputBuses);

    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
    {
        if (auto* pianoRoll = dynamic_cast<PianoRollProcessor*> (node->getProcessor()))
        {
            const auto& current = descriptors.at (id);
            for (int laneId = 1; laneId <= maxPianoRollLanes; ++laneId)
                pianoRoll->setLaneOutputCell (laneId, nullptr);
            for (const auto& lane : current.pianoRollLanes)
                if (lane.kind == PianoRollLaneKind::Mod)
                    pianoRoll->setLaneOutputCell (lane.id, router.getOrCreateSourceValueCell (id, portIdForPianoRollLane (lane.id)));
            pianoRoll->setLanes (current.pianoRollLanes);
        }
    }

    if (portsChanged)
        republishModulationRoutes();
    return portsChanged;
}

void GraphModel::setMidiRecorderPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats)
{
    // Descriptor-only, unlike setPianoRollPattern above - there's no live
    // processor push, since NodeKind::MidiRecorder's MIDI Out never plays
    // this pattern back (see that enum entry's own comment). The pattern
    // exists purely as data for the docked editor/persistence/export.
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    lengthBeats = juce::jmax (0.0625, lengthBeats);
    it->second.midiNotes = notes;
    it->second.patternLengthBeats = lengthBeats;
}

void GraphModel::setSequencerPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    it->second.midiNotes = notes;
    it->second.patternLengthBeats = lengthBeats;

    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
        if (auto* sequencer = dynamic_cast<SequencerProcessor*> (node->getProcessor()))
            sequencer->setPattern (notes, lengthBeats);
}

void GraphModel::setDrumPattern (NodeId id, std::vector<MidiNoteDescriptor> notes, double lengthBeats)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::DrumPattern)
        return;

    it->second.midiNotes = notes;
    it->second.patternLengthBeats = lengthBeats;

    if (auto* pattern = dynamic_cast<DrumPatternProcessor*> (getLiveProcessor (id)))
        pattern->setPattern (notes, lengthBeats);
}

void GraphModel::setCurveLfoPoints (NodeId id, std::vector<CurveLfoPoint> points)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::CurveLfo || points.empty())
        return;

    it->second.curvePoints = points;

    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
        if (auto* curveLfo = dynamic_cast<CurveLfoProcessor*> (node->getProcessor()))
            curveLfo->setCurve (points);
}

void GraphModel::setOscillatorWaveform (NodeId id, std::vector<CurveLfoPoint> points)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Oscillator || points.empty())
        return;

    it->second.oscillatorWaveform = points;

    if (auto* node = graph.getNodeForId (toGraphNodeId (id)))
        if (auto* oscillator = dynamic_cast<OscillatorProcessor*> (node->getProcessor()))
            oscillator->setWaveformCurve (points);
}

void GraphModel::setSaturationCurve (NodeId id, std::vector<CurveLfoPoint> points)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Saturation || points.size() < 2)
        return;

    it->second.curvePoints = points;

    if (auto* saturation = dynamic_cast<SaturationProcessor*> (getLiveProcessor (id)))
        saturation->setCustomCurve (points);
}

void GraphModel::setSamplerSample (NodeId id, juce::String path, juce::String fileName)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || ! nodeKindHoldsSample (it->second.kind))
        return;

    it->second.samplePath = std::move (path);
    it->second.sampleFileName = std::move (fileName);
}

void GraphModel::setDrumKitPads (NodeId id, const std::array<DrumPadDescriptor, kDrumKitPadCount>& pads)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::DrumKit)
        return;

    it->second.drumPads = pads;
    applyDrumPadNames (it->second);
}

void GraphModel::setResamplerSections (NodeId id, std::vector<ResamplerSection> sections, int selectedSection)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Resampler)
        return;

    it->second.resamplerSections = std::move (sections);
    it->second.resamplerSelectedSection = selectedSection;

    // The Section stepped param's choice count is rebuilt from the section
    // list every time it changes (see that ParamDescriptor's own comment
    // in ProjectController::buildDescriptor) - with zero sections the range
    // collapses to a single {0, 0} choice ("None"), since a stepped param
    // with no choices at all has no defined behaviour in the generic knob
    // machinery.
    const float maxChoice = (float) juce::jmax (0, (int) it->second.resamplerSections.size() - 1);
    const float selectedValue = juce::jlimit (0.0f, maxChoice, (float) juce::jmax (0, selectedSection));

    for (auto& param : it->second.params)
    {
        if (param.id != ResamplerPlaybackProcessor::sectionParamId)
            continue;

        param.range = { 0.0f, maxChoice };

        // The Section param's own value has to track the real selection,
        // not just its range: setParam()'s generic path clamps an incoming
        // value against `range`, so a param left reading 6 after the list
        // shrank to 3 sections would make the very next MIDI-Learn/knob
        // write silently land on a different section than the one the user
        // aimed at. Keeping it in step here (the single place the section
        // list ever changes) is what makes Prev/Next, the UI list, a
        // MIDI-mapped knob, and a freshly finalized capture all agree on
        // what "current" means.
        param.defaultValue = selectedValue;
    }
}

void GraphModel::setPianoInputDevice (NodeId id, juce::String identifier, juce::String deviceName)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::PianoInput)
        return;

    // Descriptor-only, exactly like setSamplerSample above: ProjectController
    // opens/closes the real juce::MidiInput on the live PianoInputProcessor
    // directly (getLiveProcessor() + setDevice()), not through GraphModel.
    it->second.midiInputDeviceId = std::move (identifier);
    it->second.midiInputDeviceName = std::move (deviceName);
}

void GraphModel::setMidiOutputDevice (NodeId id, juce::String identifier, juce::String deviceName)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::MidiOutput)
        return;

    // Descriptor-only, same split as setPianoInputDevice just above.
    it->second.midiOutputDeviceId = std::move (identifier);
    it->second.midiOutputDeviceName = std::move (deviceName);
}

void GraphModel::setAudioLoopTracks (NodeId id, std::vector<AudioLoopTrackDescriptor> tracks, double loopLengthBeats)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::AudioLoop)
        return;

    it->second.audioLoopTracks = std::move (tracks);
    it->second.audioLoopLengthBeats = juce::jmax (0.0625, loopLengthBeats);
}

bool GraphModel::setPluginBusEnabled (NodeId id, int busIndex, bool enabled)
{
    auto* processor = getLiveProcessor (id);
    if (processor == nullptr)
        return false;

    auto* bus = processor->getBus (true, busIndex);
    if (bus == nullptr || bus->isMain())
        return false;

    // Suspending just this node (not the whole graph) makes the audio
    // thread's per-node render op clear silence for it instead of calling
    // processBlock() while we mutate its bus layout below, which is not
    // otherwise safe to do concurrently with live processing.
    processor->suspendProcessing (true);
    processor->releaseResources();

    const bool ok = bus->enable (enabled);
    if (ok)
        processor->prepareToPlay (processor->getSampleRate(), processor->getBlockSize());

    // Re-derive the render sequence's channel counts either way — harmless
    // (a no-op in effect) if `ok` is false, and simpler than branching.
    graph.rebuild();
    applyFrozenSuspension (id);   // resumes unless frozen

    return ok;
}

void GraphModel::setNodeInOverview (NodeId id, bool inOverview)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    it->second.inOverview = inOverview;
}

void GraphModel::setOverviewNodePosition (NodeId id, juce::Point<float> position)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    it->second.overviewPosition = position;
}

void GraphModel::setNodeParentGroup (NodeId id, NodeId parentGroupId)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    it->second.parentGroupId = parentGroupId;
}

void GraphModel::setGroupName (NodeId id, juce::String name)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Group)
        return;

    it->second.name = std::move (name);
}

void GraphModel::renameNode (NodeId id, juce::String name)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    it->second.name = std::move (name);
}

void GraphModel::setNodeColor (NodeId id, juce::String color)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    it->second.nodeColor = std::move (color);
}

void GraphModel::setEditorView (NodeId id, juce::String view)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    it->second.editorView = std::move (view);
}

void GraphModel::restoreDisplayState (NodeId id, const NodeDescriptor& source)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end())
        return;

    auto& d = it->second;
    d.name = source.name;
    d.nodeColor = source.nodeColor;
    d.editorView = source.editorView;
    d.canvasPosition = source.canvasPosition;
    d.inOverview = source.inOverview;
    d.overviewPosition = source.overviewPosition;
    d.noteText = source.noteText;
    d.noteFontSize = source.noteFontSize;
    d.noteColor = source.noteColor;
    d.noteWidth = source.noteWidth;
    d.noteHeight = source.noteHeight;
    d.meterWidth = source.meterWidth;
    d.meterHeight = source.meterHeight;
    d.pianoRollWidth = source.pianoRollWidth;
    d.pianoRollHeight = source.pianoRollHeight;
    d.pianoRollScrollX = source.pianoRollScrollX;
    d.pianoRollScrollY = source.pianoRollScrollY;
}

void GraphModel::setNoteText (NodeId id, juce::String text)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Note)
        return;

    it->second.noteText = std::move (text);
}

void GraphModel::setNoteStyle (NodeId id, int fontSize, juce::String color)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Note)
        return;

    it->second.noteFontSize = juce::jlimit (8, 48, fontSize);
    it->second.noteColor = std::move (color);
}

void GraphModel::setNoteSize (NodeId id, float width, float height)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Note)
        return;

    it->second.noteWidth = juce::jlimit (120.0f, 2000.0f, width);
    it->second.noteHeight = juce::jlimit (120.0f, 2000.0f, height);
}

void GraphModel::setMeterSize (NodeId id, float width, float height)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::Meter)
        return;

    it->second.meterWidth = juce::jlimit (120.0f, 2000.0f, width);
    it->second.meterHeight = juce::jlimit (120.0f, 2000.0f, height);
}

void GraphModel::setPianoRollSize (NodeId id, float width, float height)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::PianoRoll)
        return;

    it->second.pianoRollWidth = juce::jlimit (240.0f, 4000.0f, width);
    it->second.pianoRollHeight = juce::jlimit (190.0f, 4000.0f, height);
}

void GraphModel::setPianoRollScroll (NodeId id, float x, float y)
{
    const auto it = descriptors.find (id);
    if (it == descriptors.end() || it->second.kind != NodeKind::PianoRoll)
        return;

    it->second.pianoRollScrollX = juce::jmax (0.0f, x);
    it->second.pianoRollScrollY = juce::jmax (0.0f, y);
}

} // namespace loom
