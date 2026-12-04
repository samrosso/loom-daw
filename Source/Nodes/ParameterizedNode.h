#pragma once

#include <cstdint>

namespace loom
{

/**
    Mixed into every native AudioProcessor node (Gain/Pan/Mixer, ...) so
    GraphModel can push a parameter change into the live DSP without
    special-casing each processor type by name.

    paramId uses the same numbering as the NodeDescriptor that describes this
    node (ProjectController::buildDescriptor) — GraphModel is responsible for
    keeping the two in agreement; this interface doesn't validate the id
    itself, matching setParam()'s existing "unknown id is a silent no-op"
    contract (§2.3).
*/
class ParameterizedNode
{
public:
    virtual ~ParameterizedNode() = default;

    // Called from the message thread. Implementations must only ever write
    // to a real-time-safe target (an atomic, or juce::SmoothedValue's
    // setTargetValue) — never touch anything processBlock() might be
    // reading without that safety.
    virtual void setParamValue (uint32_t paramId, float value) = 0;

    // Called from the audio thread, synchronously from within
    // ModulationRouter::deliverBlock() (see that class's own comment) -
    // NOT the message thread, unlike setParamValue above. `values` points
    // at deliverBlock()'s own stack-local scratch buffer and is only valid
    // for the duration of this call: an override that wants to use the
    // ramp during its own next processBlock() must copy it into a member
    // buffer sized (and only ever resized) in prepareToPlay, the same
    // "sized once, never reallocated on the audio thread" precedent
    // SaturationProcessor::dryBuffer already established. `numSamples` is the
    // block that was just rendered, not necessarily this target's own next
    // block's size (rare in practice - all nodes here share one graph's
    // sample rate/block size - but an override should still clamp against
    // its own buffer's capacity rather than assume the two always agree).
    //
    // The default implementation just takes the block's final value and
    // forwards to the plain setParamValue() override every node already
    // implements - today's exact behaviour, so no existing node needs to
    // change to keep compiling/working. Override this only for a param
    // whose own DSP loop can meaningfully consume a true per-sample-varying
    // target (see FilterProcessor for the first example) - most params
    // gain nothing from overriding this, since their processing has no
    // natural "true per sample" applicability (e.g. a stepped Mode param)
    // or already uses block-rate coefficients by deliberate design (see
    // FilterProcessor.h's own shelf/peak DESIGN NOTE for why that's
    // sometimes the right choice, not an oversight).
    virtual void setParamValueRamp (uint32_t paramId, const float* values, int numSamples)
    {
        if (numSamples > 0)
            setParamValue (paramId, values[numSamples - 1]);
    }

    // Called from the message thread when GraphModel's resolved set of
    // modulated (node, param) pairs changes — see
    // GraphModel::republishModulationRoutes(). `mode` is 0 = not modulated,
    // 1 = modulated at Low quality (10 ms smoothing), 2 = at High quality
    // (0 ms — the router's per-sample ramp drives the param directly). A
    // node backing its smoothed params with ModulatableParam forwards this
    // to the matching one's setModulationMode(); the default no-op is
    // correct for a node with no de-smoothable parameter.
    virtual void setParamModulated (uint32_t /*paramId*/, int /*mode*/) {}
};

} // namespace loom
