#pragma once

#include <cstdint>

namespace loom
{

/**
    Lets GraphModel push params into any native node.
    paramId matches NodeDescriptor. Unknown ids are no-ops.
*/
class ParameterizedNode
{
public:
    virtual ~ParameterizedNode() = default;

    // Message thread. Write only RT-safe targets.
    virtual void setParamValue (uint32_t paramId, float value) = 0;

    // Audio thread, from ModulationRouter::deliverBlock().
    // `values` is valid only during the call: copy it
    // into a prepareToPlay-sized buffer, clamping length.
    // The default forwards the final value.
    virtual void setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
    {
        if (numSamples > 0)
            setParamValue (paramId, values[numSamples - 1]);
    }

    // True if setParamValueRamp differs from setParamValue on the last value.
    // Must mirror the override's switch exactly.
    [[nodiscard]] virtual bool wantsRamp (uint32_t /*paramId*/) const { return false; }

    // Message thread. 0 unmodulated, 1 Low, 2 High.
    virtual void setParamModulated (uint32_t /*paramId*/, int /*mode*/) {}
};

} // namespace loom
