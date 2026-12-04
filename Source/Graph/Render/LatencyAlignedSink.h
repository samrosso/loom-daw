#pragma once

namespace loom::render
{

/**
    For sinks bypassing audio out, like MIDI Output.
    They must line up with what the listener hears.

    RenderPlanBuilder calls setPlanLatency() once per plan.
    Message thread. Delay output by plan minus input latency.
*/
struct LatencyAlignedSink
{
    virtual ~LatencyAlignedSink() = default;
    virtual void setPlanLatency (int planLatencySamples, int inputPathLatencySamples) noexcept = 0;
};

} // namespace loom::render
