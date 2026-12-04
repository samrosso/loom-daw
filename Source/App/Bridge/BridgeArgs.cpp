#include "BridgeArgs.h"

#include "../../Arrangement/ArrangementJson.h"
#include "../../Nodes/NodeKindTraits.h"

namespace loom::bridge
{

std::optional<NodeKind> nodeKindFromString (const juce::String& s)
{
    return nodeKindFromWireName (s);
}

std::optional<PortKind> portKindFromString (const juce::String& s)
{
    if (s == "audio") return PortKind::Audio;
    if (s == "midi") return PortKind::Midi;
    if (s == "control") return PortKind::Control;
    return std::nullopt;
}

std::vector<ProjectController::NodeMove> nodeMovesFromVar (const juce::var& list)
{
    std::vector<ProjectController::NodeMove> moves;
    if (const auto* items = list.getArray())
        for (const auto& move : *items)
            moves.push_back ({ static_cast<NodeId> (static_cast<int64_t> (move["nodeId"])),
                               { static_cast<float> (static_cast<double> (move["x"])),
                                 static_cast<float> (static_cast<double> (move["y"])) } });
    return moves;
}

std::vector<CurveLfoPoint> curvePointsFromVar (const juce::var& pointsVar)
{
    std::vector<CurveLfoPoint> points;
    if (const auto* pointsArray = pointsVar.getArray())
        for (const auto& v : *pointsArray)
            points.push_back ({ static_cast<float> (static_cast<double> (v.getProperty ("x", 0.0))),
                                static_cast<float> (static_cast<double> (v.getProperty ("y", 0.0))),
                                static_cast<float> (static_cast<double> (v.getProperty ("curve", 0.0))) });
    return points;
}

std::vector<AudioLoopTrackDescriptor> audioLoopTracksFromVar (const juce::var& tracksVar)
{
    std::vector<AudioLoopTrackDescriptor> tracks;
    if (const auto* tracksArray = tracksVar.getArray())
    {
        for (const auto& trackVar : *tracksArray)
        {
            AudioLoopTrackDescriptor track;
            track.muted = static_cast<bool> (trackVar.getProperty ("muted", false));
            track.soloed = static_cast<bool> (trackVar.getProperty ("soloed", false));
            // Names are free text; a colour must be "#rrggbb" or it falls back to the default.
            track.name = trackVar.getProperty ("name", "").toString();
            track.colour = normalizeArrangementColour (trackVar.getProperty ("colour", "").toString(), {});

            if (const auto* clipsArray = trackVar.getProperty ("clips", juce::var()).getArray())
            {
                for (const auto& clipVar : *clipsArray)
                {
                    AudioLoopClipDescriptor clip;
                    clip.samplePath = clipVar.getProperty ("samplePath", "").toString();
                    clip.startBeat = static_cast<double> (clipVar.getProperty ("startBeat", 0.0));
                    clip.lengthBeats = static_cast<double> (clipVar.getProperty ("lengthBeats", 4.0));
                    clip.sourceOffsetSeconds = static_cast<double> (clipVar.getProperty ("sourceOffsetSeconds", 0.0));
                    clip.stretchMode = static_cast<StretchMode> (juce::jlimit (0, 3,
                        static_cast<int> (clipVar.getProperty ("stretchMode", 0))));
                    clip.stretchBpm = static_cast<double> (clipVar.getProperty ("stretchBpm", 0.0));
                    clip.reversed = static_cast<bool> (clipVar.getProperty ("reversed", false));
                    clip.pitchSemitones = juce::jlimit (-24.0, 24.0,
                        static_cast<double> (clipVar.getProperty ("pitchSemitones", 0.0)));
                    // Clamped defensively on the way in to the design spec's
                    // [-60, +12] range. The frontend inspector should keep
                    // it in range, but this is the last stop before the
                    // descriptor layer.
                    clip.gainDb = juce::jlimit (-60.0, 12.0,
                        static_cast<double> (clipVar.getProperty ("gainDb", 0.0)));
                    clip.fadeInBeats = static_cast<double> (clipVar.getProperty ("fadeInBeats", 0.0));
                    clip.fadeInCurve = static_cast<double> (clipVar.getProperty ("fadeInCurve", 0.0));
                    clip.fadeOutBeats = static_cast<double> (clipVar.getProperty ("fadeOutBeats", 0.0));
                    clip.fadeOutCurve = static_cast<double> (clipVar.getProperty ("fadeOutCurve", 0.0));
                    clip.muted = static_cast<bool> (clipVar.getProperty ("muted", false));
                    clip.name = clipVar.getProperty ("name", "").toString();
                    clip.colour = normalizeArrangementColour (clipVar.getProperty ("colour", "").toString(), {});
                    track.clips.push_back (clip);
                }
            }

            tracks.push_back (track);
        }
    }

    return tracks;
}

std::pair<double, int> currentDeviceRateAndBlockSize (juce::AudioDeviceManager& deviceManager)
{
    auto* device = deviceManager.getCurrentAudioDevice();
    return { device != nullptr ? device->getCurrentSampleRate() : 44100.0,
             device != nullptr ? device->getCurrentBufferSizeSamples() : 512 };
}

} // namespace loom::bridge
