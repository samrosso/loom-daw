#include "NodeKindTraits.h"
#include "FadeProcessor.h"
#include "../Graph/GraphModel.h"

namespace loom
{

namespace
{
// An equal-power crossfader between two stereo inputs, see
// FadeProcessor.h and GraphTypes.h's NodeKind::Fade comment. Two
// stereo Audio Ins in declaration order (In1 -> live channels {0,2},
// In2 -> {2,4}, handled by
// GraphModel::audioChannelRangeForPort's generic per-direction
// cumulative walk), one stereo Audio Out. Balance is a plain bipolar
// continuous param: isLogarithmicParamName bails on the -1 range
// start, `stepped` defaults false, so the "mod" button + MIDI Learn
// come for free.
void buildFade (NodeDescriptor& d)
{
    d.ports.push_back ({ 1, "Audio In 1", PortKind::Audio, PortDirection::In,  2 });
    d.ports.push_back ({ 2, "Audio In 2", PortKind::Audio, PortDirection::In,  2 });
    d.ports.push_back ({ 3, "Audio Out",  PortKind::Audio, PortDirection::Out, 2 });
    d.params.push_back ({ 1, "Balance", 0.0f, { -1.0f, 1.0f }, true });
}
} // namespace

const NodeKindTraits& fadeTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Fade,
        .wireName = "fade",
        .buildDescriptor = &buildFade,
        .createProcessor = &makeNodeProcessor<FadeProcessor>,
    };
    return traits;
}

} // namespace loom
