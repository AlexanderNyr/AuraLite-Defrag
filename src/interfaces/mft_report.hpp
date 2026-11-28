#pragma once
//
// MftReport (P5-T01).
//
// Everything a "report only" tier is supposed to hand the operator, in one value
// that can be tested without a volume:
//
//   * how many fragments the table has
//   * where the mirror is, and whether it can be moved (never, in v1)
//   * the zone boundaries, and how its clusters divide between free, $MFT and
//     user files - the division has to sum exactly to the zone size, because a
//     report whose numbers do not add up is worse than no report
//   * record usage: in use, free, total
//   * where the table starts
//
// The builder only reads a snapshot; it never asks the volume anything, so the
// same numbers appear in the analysis, the report, the map and the tests.
//
#include "interfaces/snapshots.hpp"

#include <cstdint>

namespace auralite {

struct MftReport {
    // Fragments, table size and position.
    std::uint32_t fragmentCount{0};
    std::uint64_t mftClusters{0};
    Lcn mftStartLcn{0};

    // Mirror.
    Lcn mirrorStartLcn{0};
    bool mirrorMovable{false}; // false in v1: Tier 4 is a boot-time operation

    // Zone.
    Lcn zoneStartLcn{0};
    Lcn zoneEndLcn{0};
    ClusterCount zoneTotalClusters{0};
    ClusterCount zoneFreeClusters{0};
    ClusterCount zoneMftClusters{0};
    ClusterCount zoneUserClusters{0};

    // Records.
    std::uint64_t totalRecords{0};
    std::uint64_t inUseRecords{0};
    std::uint64_t freeRecords{0};

    double zoneFreePct{0.0};

    // The table's own extent list was read. A report that shows "0 fragments"
    // without this being true is reporting a failed read as a healthy table.
    bool layoutReadable{false};

    // zoneFree + zoneMft + zoneUser == zoneTotal. If this is false, one of the
    // three measurements overlaps another and every tier decision built on it is
    // suspect, so the report says so explicitly instead of rounding it away.
    bool zoneAccountingExact{false};

    // All six field groups have something to say. A zero fragment count is a
    // legitimate answer; a zone of zero length is not.
    bool complete() const noexcept {
        return zoneEndLcn > zoneStartLcn && zoneTotalClusters > 0 && totalRecords > 0;
    }
};

inline MftReport BuildMftReport(const AnalysisSnapshot& snap) {
    MftReport r{};
    r.fragmentCount = snap.mftInfo.fragmentCount;
    r.layoutReadable = snap.mftInfo.extentsReadable || !snap.mftInfo.mftExtents.empty();
    r.mftStartLcn = snap.mftInfo.mftStartLcn;
    r.mirrorStartLcn = snap.mftInfo.mft2StartLcn;
    r.mirrorMovable = false;
    for (const auto& e : snap.mftInfo.mftExtents) r.mftClusters += e.clusterCount;

    r.zoneStartLcn = snap.mftZone.zoneStartLcn;
    r.zoneEndLcn = snap.mftZone.zoneEndLcn;
    r.zoneTotalClusters = snap.mftZone.totalZoneClusters;
    r.zoneFreeClusters = snap.mftZone.freeZoneClusters;
    r.zoneMftClusters = snap.mftZone.occupiedByMftClusters;
    r.zoneUserClusters = snap.mftZone.occupiedByUserClusters;
    if (r.zoneTotalClusters == 0 && r.zoneEndLcn > r.zoneStartLcn) {
        r.zoneTotalClusters = static_cast<ClusterCount>(r.zoneEndLcn - r.zoneStartLcn);
    }
    if (r.zoneTotalClusters > 0) {
        r.zoneFreePct = 100.0 * static_cast<double>(r.zoneFreeClusters) /
                        static_cast<double>(r.zoneTotalClusters);
        const ClusterCount sum = r.zoneFreeClusters + r.zoneMftClusters + r.zoneUserClusters;
        r.zoneAccountingExact = (sum == r.zoneTotalClusters);
    }

    r.totalRecords = snap.mftInfo.totalRecords;
    r.inUseRecords = snap.mftInfo.inUseRecords;
    r.freeRecords = snap.mftInfo.freeRecords;
    if (r.freeRecords == 0 && r.totalRecords > r.inUseRecords) {
        r.freeRecords = r.totalRecords - r.inUseRecords;
    }
    return r;
}

} // namespace auralite
