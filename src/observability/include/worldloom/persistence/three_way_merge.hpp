#pragma once

#include <worldloom/observability/three_way_merge.hpp>

namespace worldloom::persistence {

using worldloom::observability::MergeActionType;
using worldloom::observability::MergeConflictReason;
using worldloom::observability::SemanticMergeStatus;
using worldloom::observability::WorldMergeOptions;
using worldloom::observability::WorldMergeConflict;
using worldloom::observability::WorldCheckpointMergeResult;
using worldloom::observability::WorldMergedFieldPatch;
using worldloom::observability::WorldPatchMergeResult;
using worldloom::observability::WorldThreeWayMerger;
using worldloom::observability::ThreeWaySemanticMerger;

} // namespace worldloom::persistence
