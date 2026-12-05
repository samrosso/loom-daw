#pragma once

namespace loom::render
{

/**
    For processors sharing state without a graph connection.

    Same token members render in serial order, always.
    Otherwise output would depend on thread scheduling.

    The token is any stable shared address.
    Read on the message thread at plan build.
*/
struct RenderOrderingGroup
{
    virtual ~RenderOrderingGroup() = default;
    [[nodiscard]] virtual const void* getRenderOrderingGroup() const noexcept = 0;
};

} // namespace loom::render
