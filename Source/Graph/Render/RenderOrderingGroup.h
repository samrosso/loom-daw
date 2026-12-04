#pragma once

namespace loom::render
{

/**
    Opt-in for processors that share state with another processor in the
    same graph without a graph connection between them.

    Every processor returning the same non-null token from
    getRenderOrderingGroup() is rendered in the serial (JUCE) order relative
    to the others, on every thread count. RenderPlanBuilder turns each group
    into extra plan-only dependencies between consecutive members. Without
    it, the parallel renderer could run the pair in either order, and the
    output would depend on scheduling.

    The token is any stable address the members share, usually their shared
    state object. Read on the message thread at plan build only.
*/
struct RenderOrderingGroup
{
    virtual ~RenderOrderingGroup() = default;
    [[nodiscard]] virtual const void* getRenderOrderingGroup() const noexcept = 0;
};

} // namespace loom::render
