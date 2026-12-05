#include "NodeKindTraits.h"
#include "PassthroughProcessor.h"

namespace loom
{

namespace
{
// Created only by createGroup and addGroupPort.
// Listed so the missing case is explained.
} // namespace

const NodeKindTraits& groupTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::Group,
        .wireName = "group",
        .creatableByName = false,
        .incrementalUndoAdd = false,
        .incrementalUndoRemove = false,
    };
    return traits;
}

const NodeKindTraits& groupInputTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::GroupInput,
        .wireName = "groupInput",
        .creatableByName = false,
        .createProcessor = &makeNodeProcessor<PassthroughProcessor>,
        .incrementalUndoAdd = false,
        .incrementalUndoRemove = false,
    };
    return traits;
}

const NodeKindTraits& groupOutputTraits()
{
    static const NodeKindTraits traits {
        .kind = NodeKind::GroupOutput,
        .wireName = "groupOutput",
        .creatableByName = false,
        .createProcessor = &makeNodeProcessor<PassthroughProcessor>,
        .incrementalUndoAdd = false,
        .incrementalUndoRemove = false,
    };
    return traits;
}

} // namespace loom
