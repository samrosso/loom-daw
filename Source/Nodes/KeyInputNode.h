#pragma once

#include "../Graph/GraphTypes.h"

#include <atomic>

namespace loom
{

/** Mixed into a processor with a sidechain-style key input (Compressor and
    Gate's Sidechain, Saturation's Key In) so it knows whether that port
    has a cable.

    DESIGN NOTE: these nodes used to treat a silent key block as "unwired"
    and fall back to detecting on the main input, since a processor cannot
    see graph topology. That broke the common case: a wired kick or hi-hat
    goes silent between hits, so the gated or ducked signal detected on
    itself in every gap. GraphModel now pushes the real wiring state here
    (GraphModel::refreshKeyInputWired, from every wire/unwire path and from
    addLiveNode). Wired means the key bus is the detector even when it is
    silent; unwired means the main input is, as before.

    setKeyInputWired runs on the message thread, isKeyInputWired on the
    audio thread. A plain relaxed atomic: nothing else is published with
    it. */
class KeyInputNode
{
public:
    virtual ~KeyInputNode() = default;

    // The descriptor's id for the key input port.
    [[nodiscard]] virtual PortId keyInputPortId() const noexcept = 0;

    void setKeyInputWired (bool wired) noexcept { keyWired.store (wired, std::memory_order_relaxed); }
    [[nodiscard]] bool isKeyInputWired() const noexcept { return keyWired.load (std::memory_order_relaxed); }

private:
    std::atomic<bool> keyWired { false };
};

} // namespace loom
