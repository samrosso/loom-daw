#pragma once

#include "../Graph/TransportState.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loom::offline
{

/*  The setup an offline render of the live graph needs, shared by
    SongExporter and FreezeRenderer. The caller has already detached the
    audio device callback; reattaching it afterwards re-prepares the graph at
    the device rate.

    begin(): message thread. Non-realtime first, so every node (sandboxed
    plugins included, see SandboxedPluginNode::nonRealtimeSpinBudgetMs)
    already knows it when prepareToPlay runs. The render thread becomes the
    audio thread and adopts tempo maps at the top of its passes, like the
    device callback it replaces. The transport ends stopped at the render
    rate; the caller sets its region, seeks and plays. Returns the rate to
    hand back to end(). */
inline double begin (juce::AudioProcessorGraph& graph, TransportState& transport, int numOutputs,
                     double sampleRate, int blockSize)
{
    const double previousSampleRate = transport.getSampleRate();

    graph.setNonRealtime (true);
    graph.setPlayConfigDetails (0, numOutputs, sampleRate, blockSize);
    graph.prepareToPlay (sampleRate, blockSize);

    transport.beginAudioThreadDriving();
    transport.stop();
    transport.setSampleRate (sampleRate);   // before any seek: requestSeekBeats converts with it

    // An offline render plays the song as written: no Link or MIDI clock
    // tempo, and its own song end. ExternalSync skips its tick while an
    // offline render runs and puts both back on the first tick after.
    transport.setTempoOverride (0.0);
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
