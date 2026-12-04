#include "NodeKindTraits.h"
#include "PassthroughProcessor.h"

namespace loom
{

namespace
{
// Node grouping: never created via this generic path — see
// ProjectController::createGroup/addGroupPort, the only real
// creation routes for these three kinds. Falls through to the
// same empty-ports/params default every other unimplemented kind
// gets; listed explicitly here (rather than silently relying on
// `default`) so "why is Group missing from this switch" has an
// answer right at the point a future reader would ask it.
// No ports or params to build.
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
