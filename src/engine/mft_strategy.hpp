#pragma once
//
// Tiered $MFT strategy (P5-T02..T05).
//
// The tiers are not "levels of aggressiveness", they are three different ways of
// dealing with a table that has been fragmented by history:
//
//   Tier 1  move $MFT::$DATA online, extent by extent, with confirmation
//   Tier 2  leave $MFT alone and clear the space *next to* it, so that natural
//           growth is contiguous (no metadata writes at all)
//   Tier 3  report only: analyse, never write
//   Tier 4  boot-time move - not available in v1 (R-014), selected -> Tier 3
//
// Selection is a pure function of what the volume can do and what the operator
// asked for, so it can be tested without a volume.
//
#include "core/types.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace auralite {

struct MftTierDecision {
    MftTier effective{MftTier::Tier3ReportOnly};
    // The operator asked for Tier 1 but did not confirm it. Tier 1 moves the one
    // file Windows never lets anyone touch casually, so silence is not consent:
    // the run falls back to report-only instead of doing it anyway.
    bool requiresConfirmation{false};
    const char* reasonKey{"IDS_MFT_TIER3_REPORT_ONLY"};
};

inline MftTierDecision SelectMftTier(MftTier requested, bool confirmed,
                                     const CapabilityBits& caps) noexcept {
    MftTierDecision d{};
    switch (requested) {
        case MftTier::Tier1Direct:
            if (!caps.supportsDirectMftMove) {
                // The volume (or this OS build) does not permit an online
                // metadata move. Tier 1 is not faked by trying anyway; the run
                // degrades to the strategy that achieves a similar result without
                // touching $MFT.
                d.effective = MftTier::Tier2Indirect;
                d.reasonKey = "IDS_MFT_TIER1_UNAVAILABLE";
                break;
            }
            if (!confirmed) {
                d.effective = MftTier::Tier3ReportOnly;
                d.requiresConfirmation = true;
                d.reasonKey = "IDS_MFT_TIER1_NEEDS_CONFIRMATION";
                break;
            }
            d.effective = MftTier::Tier1Direct;
            d.reasonKey = "IDS_MFT_TIER1_SELECTED";
            break;
        case MftTier::Tier2Indirect:
            d.effective = MftTier::Tier2Indirect;
            d.reasonKey = "IDS_MFT_TIER2_SELECTED";
            break;
        case MftTier::Tier3ReportOnly:
            d.effective = MftTier::Tier3ReportOnly;
            d.reasonKey = "IDS_MFT_TIER3_REPORT_ONLY";
            break;
        case MftTier::Tier4BootTimeDeferred:
            d.effective = MftTier::Tier3ReportOnly;
            d.reasonKey = "IDS_MFT_TIER4_UNAVAILABLE";
            break;
    }
    return d;
}

inline const char* MftTierName(MftTier tier) noexcept {
    switch (tier) {
        case MftTier::Tier1Direct: return "1 (direct)";
        case MftTier::Tier2Indirect: return "2 (indirect)";
        case MftTier::Tier3ReportOnly: return "3 (report only)";
        case MftTier::Tier4BootTimeDeferred: return "4 (boot time, not available)";
    }
    return "unknown";
}

inline const char* MftTierOutcomeName(MftTierOutcome outcome) noexcept {
    switch (outcome) {
        case MftTierOutcome::NotRequested: return "not requested";
        case MftTierOutcome::Tier1Completed: return "tier 1 completed";
        case MftTierOutcome::Tier1DowngradedToTier2: return "tier 1 downgraded to tier 2";
        case MftTierOutcome::Tier1Unavailable: return "tier 1 unavailable";
        case MftTierOutcome::Tier2Completed: return "tier 2 completed";
        case MftTierOutcome::ReportOnly: return "report only";
        case MftTierOutcome::NotAvailable: return "not available in this version";
    }
    return "unknown";
}

// Growth simulation (P5-T03 acceptance 1, DT-05).
//
// How many extents $MFT would need if it grew by `addedClusters` right now, given
// the table's current layout and the free runs of the volume. Growth appends at
// the table's tail when the clusters immediately after it are free - that is the
// whole point of Tier 2 - and otherwise starts a new extent in the first run that
// fits, splitting again when a run is too small.
//
// "<= 1 extent" is the target. A table surrounded by user files scores 1 per
// separate free run it has to reach for, which is exactly the regression the
// control group is there to show.
inline std::uint32_t SimulateGrowthExtents(const std::vector<Extent>& mftExtents,
                                           const std::vector<Extent>& freeRuns,
                                           ClusterCount addedClusters) {
    if (addedClusters == 0) return static_cast<std::uint32_t>(mftExtents.size());
    if (mftExtents.empty()) return 1;

    std::vector<Extent> runs = freeRuns;
    std::sort(runs.begin(), runs.end(),
              [](const Extent& a, const Extent& b) { return a.startLcn < b.startLcn; });

    std::uint32_t extents = static_cast<std::uint32_t>(mftExtents.size());
    ClusterCount remaining = addedClusters;
    Lcn tailEnd = mftExtents.back().startLcn + mftExtents.back().clusterCount;
    bool appendedContiguously = true;

    while (remaining > 0) {
        bool grew = false;
        for (const auto& r : runs) {
            const Lcn runEnd = r.startLcn + r.clusterCount;
            if (r.startLcn > tailEnd || runEnd <= tailEnd) continue;
            // The run covers the cluster right after the tail: growth continues
            // inside it without adding an extent.
            const ClusterCount take = std::min<ClusterCount>(remaining, runEnd - tailEnd);
            remaining -= take;
            tailEnd += take;
            grew = true;
            break;
        }
        if (grew) continue;

        // No run touches the tail: the next growth step is a new extent.
        const Extent* best = nullptr;
        for (const auto& r : runs) {
            if (r.clusterCount == 0) continue;
            if (best == nullptr || r.clusterCount > best->clusterCount) best = &r;
        }
        if (best == nullptr) break; // no free space at all; growth stops here
        (void)appendedContiguously;
        const ClusterCount take = std::min<ClusterCount>(remaining, best->clusterCount);
        remaining -= take;
        tailEnd = best->startLcn + take;
        extents += 1;
    }
    return extents;
}

} // namespace auralite
