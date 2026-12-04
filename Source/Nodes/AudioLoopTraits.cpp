#include "NodeKindTraits.h"
#include "NodeTraitsSupport.h"
#include "AudioLoopProcessor.h"
#include "../Graph/GraphModel.h"
#include "NodeStateSnapshot.h"

namespace loom
{

namespace
{
// A multitrack sample arrangement node — see AudioLoopProcessor.h.
// Spawns with one empty track (matching AudioLoopProcessor's own
// constructor, which starts with exactly one track bus beyond the
// master), the user adds samples/tracks afterward via the overlay
// editor (AudioLoopEditor.tsx). Track port ids start at 100 - see
// GraphTypes.h's own AudioLoopTrackDescriptor comment for why this
// node has no parallel per-track param id space to leave room for,
// unlike Mixer's 2*index-1 scheme. Loop Mode/Trigger Mode are plain
// stepped params, same precedent as MidiSwitch's Mode/Grid just
// above.
void buildAudioLoop (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "MIDI In", PortKind::Midi, PortDirection::In, 0 });
    d.ports.push_back ({ 2, "Audio Out", PortKind::Audio, PortDirection::Out, 2 });
    d.ports.push_back ({ 100, "Track 1 Out", PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ AudioLoopProcessor::loopModeParamId, "Loop Mode", 0.0f, { 0.0f, 1.0f }, true, std::nullopt, true });
    d.params.push_back ({ AudioLoopProcessor::triggerModeParamId, "Trigger Mode", 0.0f, { 0.0f, 2.0f }, true, std::nullopt, true });
    d.audioLoopLengthBeats = 16.0;
    d.audioLoopTracks.push_back ({});
}

void pollAudioLoop (const NodePollContext& ctx)
{
    if (auto* audioLoop = dynamic_cast<AudioLoopProcessor*> (ctx.graph.getLiveProcessor (ctx.id)))
        ctx.snapshot.audioLoopPlaybackChanges.push_back ({ ctx.id, audioLoop->getCurrentPlaybackFraction() });
}

// Nested: one AudioLoopTrack child per track, each holding its own
// AudioLoopClip children, mirroring the in-memory tracks 1:1.
void saveAudioLoop (const NodeDescriptor& d, juce::ValueTree& vt)
{
    vt.setProperty (VT::audioLoopLength, d.audioLoopLengthBeats, nullptr);

    for (const auto& track : d.audioLoopTracks)
        vt.appendChild (audioLoopTrackToVT (track), nullptr);
}

void loadAudioLoop (NodeDescriptor& d, const juce::ValueTree& vt)
{
    d.audioLoopLengthBeats = static_cast<double> (vt.getProperty (VT::audioLoopLength, 16.0));

    for (auto child : vt)
        if (child.getType() == VT::AudioLoopTrack)
            d.audioLoopTracks.push_back (audioLoopTrackFromVT (child));
}

// One child array per track (array order is track identity, see
// AudioLoopTrackDescriptor), each holding its own clip array.
void writeAudioLoopBridge (const NodeDescriptor& d, juce::DynamicObject& obj, bool)
{
    obj.setProperty ("audioLoopLengthBeats", d.audioLoopLengthBeats);

    juce::Array<juce::var> tracks;
    for (const auto& track : d.audioLoopTracks)
    {
        juce::Array<juce::var> clips;
        for (const auto& clip : track.clips)
        {
            auto* clipObj = new juce::DynamicObject();
            clipObj->setProperty ("samplePath", clip.samplePath);
            clipObj->setProperty ("startBeat", clip.startBeat);
            clipObj->setProperty ("lengthBeats", clip.lengthBeats);
            clipObj->setProperty ("sourceOffsetSeconds", clip.sourceOffsetSeconds);
            clipObj->setProperty ("stretchMode", static_cast<int> (clip.stretchMode));
            clipObj->setProperty ("stretchBpm", clip.stretchBpm);
            clipObj->setProperty ("reversed", clip.reversed);
            clipObj->setProperty ("pitchSemitones", clip.pitchSemitones);
            clipObj->setProperty ("gainDb", clip.gainDb);
            clipObj->setProperty ("fadeInBeats", clip.fadeInBeats);
            clipObj->setProperty ("fadeInCurve", clip.fadeInCurve);
            clipObj->setProperty ("fadeOutBeats", clip.fadeOutBeats);
            clipObj->setProperty ("fadeOutCurve", clip.fadeOutCurve);
            clipObj->setProperty ("muted", clip.muted);
            clipObj->setProperty ("name", clip.name);
            clipObj->setProperty ("colour", clip.colour);
            clips.add (juce::var (clipObj));
        }

        auto* trackObj = new juce::DynamicObject();
        trackObj->setProperty ("clips", clips);
        trackObj->setProperty ("muted", track.muted);
        trackObj->setProperty ("soloed", track.soloed);
        trackObj->setProperty ("name", track.name);
        trackObj->setProperty ("colour", track.colour);
        tracks.add (juce::var (trackObj));
    }
    obj.setProperty ("audioLoopTracks", tracks);
}
} // namespace

const NodeKindTraits& audioLoopTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::AudioLoop,
        .wireName = "audioLoop",
        .buildDescriptor = &buildAudioLoop,
        .createProcessor = &makeNodeProcessor<AudioLoopProcessor>,
        .pollState = &pollAudioLoop,
        .saveState = &saveAudioLoop,
        .loadState = &loadAudioLoop,
        .writeBridgeState = &writeAudioLoopBridge,
        .incrementalUndoAdd = false,
    };
    return traits;
}

} // namespace loom
