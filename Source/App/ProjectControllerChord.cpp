#include "ProjectController.h"

#include "../Nodes/ChordProcessor.h"

namespace loom
{

int ProjectController::armChordLearn (NodeId id, int target)
{
    const auto* desc = graphModel.getNodeDescriptor (id);
    auto* chordNode = dynamic_cast<ChordProcessor*> (graphModel.getLiveProcessor (id));
    if (desc == nullptr || desc->kind != NodeKind::Chord || chordNode == nullptr || desc->isFrozen())
        return ChordProcessor::learnOff;

    target = juce::jlimit (ChordProcessor::learnMain, chord::numSlots - 1, target);
    const int next = chordNode->learnTarget() == target ? ChordProcessor::learnOff : target;
    chordNode->armLearn (next);
    return next;
}

} // namespace loom
