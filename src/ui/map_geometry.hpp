#pragma once
//
// MapGeometry (P6-T03 / P7-T02 support).
//
// The drive map is a grid of cells over the cluster range. Everything the view
// needs to know about that grid - which clusters a cell covers, which cell holds a
// given LCN, what a mouse position maps to, and how zoom and pan change the answer -
// lives here, with no D2D and no HWND, so the 1,000-click hit-test requirement can be
// checked on any machine.
//
// The grid covers a window of the volume: at zoom 1 the window is the whole volume,
// at higher zoom it is a slice that can be panned. Invariants:
//   1. the cells of the window partition it exactly - no gap, no overlap;
//   2. hit-test and reverse lookup are inverses for every cluster in the window;
//   3. anything outside the window is reported as out of range, never clamped to a
//      plausible-looking LCN that would make a tooltip lie.
//
#include "core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace auralite {

struct LcnSpan {
    ClusterCount first{0};
    ClusterCount count{0};
    bool empty() const noexcept { return count == 0; }
    ClusterCount last() const noexcept { return first + count; } // exclusive
};

class MapGeometry {
public:
    static constexpr int kMaxZoom = 16;

    MapGeometry() = default;

    MapGeometry(ClusterCount totalClusters, int cols, int rows, int zoom, ClusterCount viewFirst = 0)
        : total_(totalClusters),
          cols_(std::max(1, cols)),
          rows_(std::max(1, rows)),
          zoom_(std::clamp(zoom, 1, kMaxZoom)),
          viewFirst_(viewFirst) {
        RecomputeSpan();
        ClampPan();
    }

    ClusterCount TotalClusters() const noexcept { return total_; }
    int Cols() const noexcept { return cols_; }
    int Rows() const noexcept { return rows_; }
    int Zoom() const noexcept { return zoom_; }
    ClusterCount ViewFirst() const noexcept { return viewFirst_; }

    // Clusters covered by one cell at the current zoom. At least 1, so zooming in
    // past one-cluster-per-cell stops rather than inventing empty cells.
    ClusterCount CellSpan() const noexcept { return span_; }

    std::size_t Cells() const noexcept {
        return static_cast<std::size_t>(cols_) * static_cast<std::size_t>(rows_);
    }

    // Clusters the window can show at this zoom (before clipping to the volume end).
    ClusterCount WindowClusters() const noexcept {
        return static_cast<ClusterCount>(Cells() * static_cast<std::size_t>(span_));
    }

    bool CoversWholeVolume() const noexcept { return viewFirst_ == 0 && WindowClusters() >= total_; }

    // Cells that actually carry clusters; the tail of the grid can be empty when the
    // volume or the window does not divide evenly.
    std::size_t NonEmptyCells() const noexcept {
        std::size_t n = 0;
        const std::size_t cells = Cells();
        for (std::size_t idx = 0; idx < cells; ++idx) {
            const std::uint64_t first = static_cast<std::uint64_t>(viewFirst_) +
                                        static_cast<std::uint64_t>(idx) * static_cast<std::uint64_t>(span_);
            if (first >= static_cast<std::uint64_t>(total_)) break;
            ++n;
        }
        return n;
    }

    bool InRange(int col, int row) const noexcept {
        return col >= 0 && row >= 0 && col < cols_ && row < rows_;
    }

    // Exact cluster range of a cell. Out-of-range cells, and cells past the end of
    // the volume, return an empty span instead of a bogus one.
    LcnSpan CellAt(int col, int row) const noexcept {
        LcnSpan out{};
        if (!InRange(col, row)) return out;
        const std::uint64_t idx = static_cast<std::uint64_t>(row) * static_cast<std::uint64_t>(cols_) +
                                  static_cast<std::uint64_t>(col);
        const std::uint64_t first =
            static_cast<std::uint64_t>(viewFirst_) + idx * static_cast<std::uint64_t>(span_);
        if (first >= static_cast<std::uint64_t>(total_)) return out;
        out.first = static_cast<ClusterCount>(first);
        const std::uint64_t remaining = static_cast<std::uint64_t>(total_) - first;
        out.count = static_cast<ClusterCount>(
            std::min<std::uint64_t>(remaining, static_cast<std::uint64_t>(span_)));
        return out;
    }

    // Which cell paints this cluster. {-1, -1} means "not in the current window",
    // which is what the selection code needs in order to say "zoom out to see it".
    std::pair<int, int> CellForLcn(ClusterCount lcn) const noexcept {
        if (span_ == 0 || lcn < viewFirst_ || lcn >= total_) return {-1, -1};
        const std::uint64_t idx =
            static_cast<std::uint64_t>(lcn - viewFirst_) / static_cast<std::uint64_t>(span_);
        if (idx >= Cells()) return {-1, -1};
        const int col = static_cast<int>(idx % static_cast<std::uint64_t>(cols_));
        const int row = static_cast<int>(idx / static_cast<std::uint64_t>(cols_));
        return {col, row};
    }

    // Pixel position -> cell. Returns false outside the drawn grid, which is what the
    // tooltip and selection code need in order to ignore clicks on the border.
    bool HitTest(int x, int y, int cellW, int cellH, int* col, int* row) const noexcept {
        if (cellW <= 0 || cellH <= 0 || x < 0 || y < 0) return false;
        const int c = x / cellW;
        const int r = y / cellH;
        if (!InRange(c, r)) return false;
        if (col) *col = c;
        if (row) *row = r;
        return true;
    }

    // Pixel position -> the cluster range under the cursor, in one step.
    bool HitTestSpan(int x, int y, int cellW, int cellH, LcnSpan* span) const noexcept {
        int c = 0;
        int r = 0;
        if (!HitTest(x, y, cellW, cellH, &c, &r)) return false;
        const LcnSpan s = CellAt(c, r);
        if (s.empty()) return false;
        if (span) *span = s;
        return true;
    }

    // A different grid for the same volume - resize or zoom. The cluster count never
    // changes, so hit-testing stays correct across them (P7-T02 accept 3).
    MapGeometry WithGrid(int cols, int rows) const noexcept {
        return MapGeometry(total_, cols, rows, zoom_, viewFirst_);
    }
    MapGeometry WithZoom(int zoom) const noexcept {
        return MapGeometry(total_, cols_, rows_, zoom, viewFirst_);
    }
    MapGeometry WithPan(ClusterCount firstCluster) const noexcept {
        return MapGeometry(total_, cols_, rows_, zoom_, firstCluster);
    }

    // First cluster of the last possible window at this zoom - the pan limit.
    ClusterCount MaxPan() const noexcept {
        const ClusterCount window = WindowClusters();
        return window >= total_ ? 0 : static_cast<ClusterCount>(total_ - window);
    }

private:
    void RecomputeSpan() {
        const std::uint64_t cells = static_cast<std::uint64_t>(Cells());
        const std::uint64_t perCell =
            (static_cast<std::uint64_t>(total_) + cells - 1) / std::max<std::uint64_t>(cells, 1);
        const std::uint64_t zoomed =
            (perCell + static_cast<std::uint64_t>(zoom_) - 1) / static_cast<std::uint64_t>(zoom_);
        span_ = static_cast<ClusterCount>(std::max<std::uint64_t>(zoomed, 1));
    }

    void ClampPan() {
        if (viewFirst_ > total_) viewFirst_ = total_;
        const ClusterCount maxPan = MaxPan();
        if (viewFirst_ > maxPan) viewFirst_ = maxPan;
    }

    ClusterCount total_{0};
    int cols_{1};
    int rows_{1};
    int zoom_{1};
    ClusterCount viewFirst_{0};
    ClusterCount span_{1};
};

} // namespace auralite
