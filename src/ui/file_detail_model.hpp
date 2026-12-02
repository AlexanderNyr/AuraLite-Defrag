#pragma once
//
// Per-file detail view (P6-T05).
//
// The dialog that opens on a file shows its extent list - VCN, LCN, cluster count -
// and the fragment count. Two things have to be true and can be checked without a
// screen:
//
//   1. the rows are a 1:1 rendering of what the filesystem reported: no merging of
//      adjacent extents into a "nicer" row, no reordering, no rounding. P6-T05
//      accepts "extent rows match FSCTL_GET_RETRIEVAL_POINTERS 100%";
//   2. the layout survives 2x string expansion (UI-02): labels may double under
//      localisation, so column widths are computed from the labels, not hardcoded.
//
#include "core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace auralite {

enum class ExtentSource : std::uint8_t {
    Snapshot = 0,  // the extents the analysis pass recorded
    LiveQuery,     // a fresh query through IFileSystemAdapter::Extents() for this file
};

struct ExtentRow {
    std::uint32_t index{0};  // 1-based, as shown in the dialog
    ClusterCount startVcn{0};
    Lcn startLcn{0};
    ClusterCount clusterCount{0};
    bool contiguousWithPrevious{true}; // false marks a gap/overlap in the VCN space
};

struct FileDetail {
    FileId id{kInvalidFileId};
    std::string name;
    std::string path;
    std::uint64_t sizeBytes{0};
    std::uint32_t fragmentCount{0};
    FileCategory category{FileCategory::Other};
    FileState state{FileState::Ready};
    std::vector<ExtentRow> extents;
    ClusterCount totalClusters{0};
    ExtentSource source{ExtentSource::Snapshot};
    bool vcnContiguous{true}; // every extent starts where the previous one ended
    bool totalsMatch{true};   // sum of the rows equals the snapshot's allocated clusters
    bool queryFailed{false};  // a live query was asked for and refused; rows are from the snapshot

    bool empty() const noexcept { return extents.empty(); }
    std::size_t RowCount() const noexcept { return extents.size(); }
};

// Builds the dialog's data. When `liveExtents` is provided the rows come from it and
// the source is reported as LiveQuery; when it is null - or the live query is empty
// while the snapshot has extents - the snapshot's extents are used and the dialog says
// so, because a reader comparing against FSCTL_GET_RETRIEVAL_POINTERS needs to know
// which of the two it is looking at.
inline FileDetail BuildFileDetail(const FileEntry& file,
                                 const std::vector<Extent>* liveExtents = nullptr) {
    FileDetail detail{};
    detail.id = file.id;
    detail.name = file.name;
    detail.path = file.path;
    detail.sizeBytes = file.sizeBytes;
    detail.fragmentCount = file.fragmentCount;
    detail.category = file.category;
    detail.state = file.state;

    const std::vector<Extent>* chosen = &file.extents;
    if (liveExtents != nullptr) {
        if (liveExtents->empty() && !file.extents.empty()) {
            detail.queryFailed = true;
            detail.source = ExtentSource::Snapshot;
        } else {
            chosen = liveExtents;
            detail.source = ExtentSource::LiveQuery;
        }
    }

    detail.extents.reserve(chosen->size());
    ClusterCount running = 0;   // sum of clusters so far
    ClusterCount nextVcn = 0;
    bool contiguous = true;
    bool first = true;
    for (const Extent& e : *chosen) {
        ExtentRow row{};
        row.index = static_cast<std::uint32_t>(detail.extents.size() + 1);
        row.startVcn = e.startVcn;
        row.startLcn = e.startLcn;
        row.clusterCount = e.clusterCount;
        row.contiguousWithPrevious = first ? (e.startVcn == 0) : (e.startVcn == nextVcn);
        if (!row.contiguousWithPrevious) contiguous = false;
        first = false;
        running = static_cast<ClusterCount>(running + e.clusterCount);
        nextVcn = static_cast<ClusterCount>(e.startVcn + e.clusterCount);
        detail.extents.push_back(row);
    }
    detail.totalClusters = running;
    detail.vcnContiguous = contiguous;
    detail.totalsMatch = (file.allocatedClusters == 0) || (running == file.allocatedClusters);
    return detail;
}

// ---- layout ------------------------------------------------------------------

// Fixed numeric columns are sized from digit counts; label columns from the label
// text times the expansion factor. Anything readable-only goes through here so that
// the 2x expansion test measures the same numbers the dialog uses.
constexpr int kDetailDialogMinWidthPx = 640;
constexpr int kDetailRowEmPx = 13;

struct DetailLayout {
    int vcnCol{0};
    int lcnCol{0};
    int countCol{0};
    int totalWidth{0};
};

// Rough proportional-font advance: 0.55 em per character, 0.62 em per digit. It is an
// estimate on purpose - the exact width comes from the GDI text extent in the dialog -
// but it is the same estimate in the test and in the dialog, so "fits" means the same
// thing in both.
inline int EstimateTextWidthPx(std::string_view text, int emPx = kDetailRowEmPx) {
    double width = 0.0;
    for (char c : text) {
        if (c >= '0' && c <= '9') {
            width += 0.62 * static_cast<double>(emPx);
        } else {
            width += 0.55 * static_cast<double>(emPx);
        }
    }
    return static_cast<int>(width + 0.5);
}

inline DetailLayout ComputeDetailLayout(double expandFactor = 1.0, int paddingPx = 16) {
    const std::string_view vcnLabel = "Virtual cluster (VCN)";
    const std::string_view lcnLabel = "Logical cluster (LCN)";
    const std::string_view countLabel = "Clusters";
    const double expand = expandFactor > 0.0 ? expandFactor : 1.0;

    DetailLayout layout{};
    // Digits are not translated; the widest value a volume can produce is a 10-digit
    // LCN, so the numeric columns do not grow with expansion - only their labels do.
    const int vcnDigits = EstimateTextWidthPx("4294967295");
    const int lcnDigits = EstimateTextWidthPx("18446744073709551615");
    const int countDigits = EstimateTextWidthPx("4294967295");
    layout.vcnCol = std::max(vcnDigits, static_cast<int>(EstimateTextWidthPx(vcnLabel) * expand)) + paddingPx;
    layout.lcnCol = std::max(lcnDigits, static_cast<int>(EstimateTextWidthPx(lcnLabel) * expand)) + paddingPx;
    layout.countCol = std::max(countDigits, static_cast<int>(EstimateTextWidthPx(countLabel) * expand)) + paddingPx;
    layout.totalWidth = layout.vcnCol + layout.lcnCol + layout.countCol;
    return layout;
}

} // namespace auralite
