#pragma once
//
// Cluster map categories (P5-T01, R-066).
//
// One function decides what colour a cluster gets, and everything that draws a
// map - the SVG renderer that produces the documentation images, the CLI summary,
// and (later) the GUI - asks it rather than re-deriving the rules. Two entry
// points that disagree about what "$MFT zone" means is exactly the kind of bug
// that survives because each half looks reasonable on its own.
//
#include "interfaces/snapshots.hpp"

#include <cstdint>
#include <vector>

namespace auralite {

enum class MapCategory : std::uint8_t {
    Free = 0,
    FreeInZone,   // reserved for $MFT growth, currently unused
    Used,         // ordinary allocated cluster
    UsedFragmented, // allocated cluster belonging to a file with >1 extent
    UsedInZone,   // user file inside the reserved zone
    Mft,          // $MFT::$DATA itself
    MftMirror,    // $MFTMirr
    Count
};

inline const char* MapCategoryName(MapCategory c) noexcept {
    switch (c) {
        case MapCategory::Free: return "free";
        case MapCategory::FreeInZone: return "free in $MFT zone";
        case MapCategory::Used: return "used";
        case MapCategory::UsedFragmented: return "used (fragmented file)";
        case MapCategory::UsedInZone: return "user file in $MFT zone";
        case MapCategory::Mft: return "$MFT";
        case MapCategory::MftMirror: return "$MFTMirr";
        case MapCategory::Count: break;
    }
    return "unknown";
}

// The whole map in one pass: a category per cluster plus the totals. Building the
// totals from the same walk that assigns the categories means the legend and the
// picture cannot disagree.
struct MapModel {
    std::vector<MapCategory> categories;
    std::uint64_t counts[static_cast<std::size_t>(MapCategory::Count)]{};

    std::uint64_t Count(MapCategory c) const noexcept {
        return counts[static_cast<std::size_t>(c)];
    }
};

inline MapModel BuildMapModel(const AnalysisSnapshot& snap) {
    MapModel m{};
    const std::size_t total = static_cast<std::size_t>(snap.geometry.totalClusters);
    m.categories.assign(total, MapCategory::Free);
    if (total == 0) return m;

    const bool hasZone = snap.mftZone.zoneEndLcn > snap.mftZone.zoneStartLcn;
    const Lcn zoneStart = snap.mftZone.zoneStartLcn;
    const Lcn zoneEnd = snap.mftZone.zoneEndLcn;

    // The bitmap is the authority on allocated/free. Starting from the file list
    // instead would paint every allocated cluster that belongs to something the
    // list does not contain - other metadata, a file whose record was unreadable -
    // as free, and the map would then contradict the volume.
    if (snap.bitmap.totalClusters > 0) {
        for (std::size_t i = 0; i < total && i < snap.bitmap.totalClusters; ++i) {
            m.categories[i] = snap.bitmap.IsAllocated(static_cast<Lcn>(i)) ? MapCategory::Used
                                                                           : MapCategory::Free;
        }
    }

    // Metadata first: it owns its clusters regardless of what else overlaps them.
    const auto mark = [&m](const std::vector<Extent>& extents, MapCategory c) {
        for (const auto& e : extents) {
            for (ClusterCount k = 0; k < e.clusterCount; ++k) {
                const std::uint64_t idx = static_cast<std::uint64_t>(e.startLcn) + k;
                if (idx < m.categories.size()) m.categories[idx] = c;
            }
        }
    };
    mark(snap.mftInfo.mftExtents, MapCategory::Mft);
    for (const auto& f : snap.files) {
        if (f.id != kMftMirrFileId) continue;
        mark(f.extents, MapCategory::MftMirror);
    }

    // Then user data, then the zone colour for whatever is left inside it.
    for (const auto& f : snap.files) {
        if (f.flags.isMetadata || f.flags.isDirectory || f.extents.empty()) continue;
        const MapCategory c = (f.extents.size() > 1) ? MapCategory::UsedFragmented : MapCategory::Used;
        for (const auto& e : f.extents) {
            for (ClusterCount k = 0; k < e.clusterCount; ++k) {
                const std::uint64_t idx = static_cast<std::uint64_t>(e.startLcn) + k;
                if (idx >= m.categories.size()) continue;
                MapCategory& cur = m.categories[idx];
                if (cur == MapCategory::Mft || cur == MapCategory::MftMirror) continue;
                cur = c;
            }
        }
    }

    if (hasZone) {
        const std::uint64_t from = static_cast<std::uint64_t>(zoneStart);
        const std::uint64_t to = static_cast<std::uint64_t>(zoneEnd);
        for (std::uint64_t i = from; i < to && i < m.categories.size(); ++i) {
            MapCategory& cur = m.categories[i];
            if (cur == MapCategory::Mft || cur == MapCategory::MftMirror) continue;
            if (cur == MapCategory::Free) {
                cur = MapCategory::FreeInZone;
            } else if (cur == MapCategory::Used || cur == MapCategory::UsedFragmented) {
                cur = MapCategory::UsedInZone;
            }
        }
    }

    for (const auto c : m.categories) {
        m.counts[static_cast<std::size_t>(c)] += 1;
    }
    return m;
}

} // namespace auralite
