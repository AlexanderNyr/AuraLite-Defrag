#pragma once
//
// ExecutionOutcome is the value type an execution mode returns to its caller.
// It lives in interfaces/ (L0) rather than engine/ (L4) because it is part of
// the IExecutionMode contract: `ExecuteWithOutcome` returns it, the operation
// controller stores it, and the L5 differential oracle consumes it to attach
// engine-reported counters to a normalised run. Keeping it in engine/ forced
// every consumer to reach down into L4, which the layering audit correctly
// flagged.
//
#include "interfaces/snapshots.hpp"

#include <cstdint>
#include <vector>

namespace auralite {

struct ExecutionOutcome {
    std::uint64_t stepsCompleted{0};
    std::uint64_t stepsSkipped{0};
    std::uint64_t stepsVerified{0};
    ClusterCount clustersMoved{0};
    std::uint64_t bytesMoved{0};
    std::vector<SkippedPlanItem> runtimeSkips;
    // Files the planner dropped before any move was attempted (no contiguous free
    // run large enough, exclusion, metadata...). Without these a plan that selects
    // nothing reports "Moves completed: 0 | Skipped: 0", which reads as "there was
    // nothing to do" rather than "this file needed 40 MB of contiguous free space
    // and the volume does not have it".
    std::vector<SkippedPlanItem> planSkips;

    // MFT strategy accounting (P5-T02..T05). Tier 1 is only trustworthy if the
    // run says how many extents of $MFT it moved, how many checkpoints it took
    // before them, and that it never touched $MFTMirr.
    MftTierOutcome mftTierOutcome{MftTierOutcome::NotRequested};
    std::uint64_t mftExtentsMoved{0};
    std::uint64_t mftCheckpoints{0};
    // Structurally 0: the executor refuses a move whose target is $MFTMirr
    // before calling the backend. The counter exists so a test can prove it.
    std::uint64_t mftMirrMoves{0};
    // Zone evacuation (P5-T05): user-file clusters inside the MFT Zone before and
    // after the run. Metadata clusters are excluded - they are not evacuated.
    ClusterCount zoneUserClustersBefore{0};
    ClusterCount zoneUserClustersAfter{0};
    ClusterCount zoneClustersFreed{0};
};

} // namespace auralite
