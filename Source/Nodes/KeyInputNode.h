#pragma once

#include "../Graph/GraphTypes.h"

#include <atomic>

namespace loom
{

/** Tells sidechain processors whether their key port is wired.

    DESIGN NOTE: silence doesn't mean unwired.
    Treating it so made ducked signals detect on themselves.
    GraphModel::refreshKeyInputWired pushes the real state.

    Set on the message thread, read on audio, relaxed atomic. */
class KeyInputNode
{
public:
    virtual ~KeyInputNode() = default;

    // The descriptor's key port id.
    [[nodiscard]] virtual PortId keyInputPortId() const noexcept = 0;

    void setKeyInputWired (bool wired) noexcept { keyWired.store (wired, std::memory_order_relaxed); }
    [[nodiscard]] bool isKeyInputWired() const noexcept { return keyWired.load (std::memory_order_relaxed); }

private:
    std::atomic<bool> keyWired { false };
};

} // namespace loom
