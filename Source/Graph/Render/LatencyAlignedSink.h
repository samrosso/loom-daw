#pragma once

namespace loom::render
{

/**
    Opt-in for a sink that leaves the graph some other way than the audio
    output (MIDI Output, which sends to hardware) and must line up with what
    the listener hears.

    RenderPlanBuilder calls setPlanLatency() on the message thread once per
    built plan: the plan's total latency (what the audio output is late by)
    and the latency already on this node's own input path. The difference is
    how much later than its render time the sink's output must leave.
*/
struct LatencyAlignedSink
{
    virtual ~LatencyAlignedSink() = default;
    virtual void setPlanLatency (int planLatencySamples, int inputPathLatencySamples) noexcept = 0;
};

} // namespace loom::render
