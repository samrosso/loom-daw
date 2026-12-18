#pragma once

#include "../Graph/TransportState.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom::offline
{

/*  Offline render setup for SongExporter and FreezeRenderer.
    Device callback must already be detached.

    begin(): message thread. Sets non-realtime before
    prepareToPlay, so sandboxed plugins know. The transport
    ends stopped. Returns the rate for end(). */
inline double begin (juce::AudioProcessorGraph& graph, TransportState& transport, int numOutputs,
                     double sampleRate, int blockSize)
{
    const double previousSampleRate = transport.getSampleRate();

    graph.setNonRealtime (true);
    graph.setPlayConfigDetails (0, numOutputs, sampleRate, blockSize);
    graph.prepareToPlay (sampleRate, blockSize);

    transport.stop();

    // Offline plays the song as written, ignoring sync.
    // ExternalSync restores its overrides afterwards.
    // Before driving, so lengths read this map.
    transport.setTempoOverride (0.0);

    transport.beginAudioThreadDriving();
    transport.setSampleRate (sampleRate);   // before any seek, which converts with it.
    transport.setSongRegionSuspended (false);
    return previousSampleRate;
}

/*  Message thread. Releases the graph and puts the transport back. */
inline void end (juce::AudioProcessorGraph& graph, TransportState& transport, double previousSampleRate)
{
    graph.releaseResources();
    graph.setNonRealtime (false);
    transport.stop();
    transport.setSampleRate (previousSampleRate);
    transport.endAudioThreadDriving();
}

} // namespace loom::offline
