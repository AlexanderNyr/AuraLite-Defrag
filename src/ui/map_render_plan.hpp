#pragma once
//
// Map render plan (P7-T02, R-075 / R-068).
//
// The Direct2D renderer used to rebuild and re-upload the whole map bitmap on every paint,
// and the window let Windows erase the background before each paint. Both are invisible on a
// small volume and both are exactly what the plan forbids: "0 flicker frames over 100 resizes"
// and "p99 <= 16 ms at 4M clusters". Neither can be measured inside a D2D call, so everything
// that decides *what* to draw lives here, where it is pure and testable on any machine:
//
//   * the zoom model (1x / 4x / 16x, clamped to what the volume can actually show);
//   * the LCN axis labels, which are the difference between a picture and a map;
//   * the bitmap cache key - re-upload only when the pixels, the palette or the size changed;
//   * incremental invalidation - the dirty rectangles between two frames;
//   * the resize decision - reuse the aggregation when only the rectangle changed;
//   * the present-loop model, which is how "0 torn frames over 100 resizes" becomes a number.
//
// The D2D layer (d2d_renderer.cpp) only executes this plan. If a rule is wrong it is wrong
// here, in a test, and not in a screenshot taken by hand on one machine at one DPI.
//
#include "reporting/cluster_aggregator.hpp"
#include "ui/map_geometry.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace auralite {

// ---- zoom -------------------------------------------------------------------

// The three zoom levels the plan names. Zoom is a multiplier on the cluster span of a cell,
// not a scaling of the picture: zooming in shows fewer clusters in the same number of cells,
// which is why hit-testing has to be recomputed rather than rescaled.
inline constexpr std::array<int, 3> kZoomLevels{1, 4, 16};

inline bool IsValidZoom(int zoom) noexcept {
    return std::find(kZoomLevels.begin(), kZoomLevels.end(), zoom) != kZoomLevels.end();
}

// The next level up, wrapping back to 1x. Used by the Ctrl+mouse-wheel path.
inline int NextZoom(int zoom) noexcept {
    for (std::size_t i = 0; i < kZoomLevels.size(); ++i) {
        if (kZoomLevels[i] == zoom) return kZoomLevels[(i + 1) % kZoomLevels.size()];
    }
    return kZoomLevels.front();
}

// A zoom level is only offered when it shows something the previous level could not: if a
// cell already covers a single cluster at 1x, 16x magnifies one cluster into 16 cells and
// tells the user nothing. The menu greys the level out rather than lying about it.
inline bool ZoomShowsNewDetail(ClusterCount totalClusters, int cols, int rows, int zoom) noexcept {
    if (totalClusters == 0 || cols <= 0 || rows <= 0) return false;
    const MapGeometry at1x(totalClusters, cols, rows, 1, 0);
    if (at1x.CellSpan() <= 1) return false; // already one cluster per cell
    const MapGeometry atZoom(totalClusters, cols, rows, zoom, 0);
    return atZoom.CellSpan() < at1x.CellSpan();
}

// The highest zoom that still shows new detail, so the UI can enable exactly that much.
inline int MaxUsefulZoom(ClusterCount totalClusters, int cols, int rows) noexcept {
    int best = 1;
    for (int zoom : kZoomLevels) {
        if (ZoomShowsNewDetail(totalClusters, cols, rows, zoom)) best = zoom;
    }
    return best;
}

// ---- LCN axis labels ---------------------------------------------------------

struct LcnAxisLabel {
    ClusterCount lcn{0};    // the cluster the label sits at
    double fraction{0.0};   // 0..1 along the axis, where the text is drawn
    std::string text;       // "0", "19.5G", ...
};

// Binary units, because this is a disk map and every other number in the product is binary:
// a label that says "20 GB" about 19.5 GiB of clusters is a small, constant lie.
inline std::string FormatClusterOffset(ClusterCount lcn, std::uint32_t bytesPerCluster) {
    const double bytes = static_cast<double>(lcn) * static_cast<double>(bytesPerCluster);
    if (bytes <= 0.0) return "0";
    const char* units[] = {"B", "K", "M", "G", "T", "P"};
    double value = bytes;
    int unit = 0;
    while (value >= 1024.0 && unit < 5) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[32]{};
    if (unit == 0) {
        std::snprintf(buffer, sizeof(buffer), "%.0f%s", value, units[unit]);
    } else if (value >= 100.0) {
        std::snprintf(buffer, sizeof(buffer), "%.0f%s", value, units[unit]);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.1f%s", value, units[unit]);
    }
    return buffer;
}

// Five labels: both ends and three in between, at the cluster the cell under that fraction
// starts at. The labels describe the *window*, so they move when the user pans or zooms in -
// a static axis on a zoomable map is a picture frame, not a coordinate system.
inline std::vector<LcnAxisLabel> BuildLcnAxisLabels(const MapGeometry& geometry,
                                                    std::uint32_t bytesPerCluster,
                                                    int ticks = 5) {
    std::vector<LcnAxisLabel> labels;
    if (ticks < 2) ticks = 2;
    const ClusterCount window = geometry.WindowClusters();
    const ClusterCount first = geometry.ViewFirst();
    const ClusterCount total = geometry.TotalClusters();
    if (total == 0 || window == 0) return labels;

    for (int i = 0; i < ticks; ++i) {
        const double fraction = static_cast<double>(i) / static_cast<double>(ticks - 1);
        ClusterCount lcn = first + static_cast<ClusterCount>(static_cast<double>(window) * fraction);
        if (lcn > total) lcn = total;
        LcnAxisLabel label{};
        label.lcn = lcn;
        label.fraction = fraction;
        label.text = FormatClusterOffset(lcn, bytesPerCluster);
        labels.push_back(std::move(label));
    }
    // The last label must name the end of the window, not one cluster past it.
    if (!labels.empty()) {
        labels.back().fraction = 1.0;
    }
    return labels;
}

// ---- bitmap cache ------------------------------------------------------------

// 64-bit FNV-1a over the pixels. The map grid is bounded by the cell count (at most a few
// tens of thousands of cells), so hashing it costs tens of microseconds - far less than the
// upload it avoids, and exact, unlike sampling "a few cells and hoping".
inline std::uint64_t HashPixels(const std::vector<std::uint32_t>& pixels) noexcept {
    std::uint64_t hash = 1469598103934665603ULL;
    for (std::uint32_t pixel : pixels) {
        for (int byte = 0; byte < 4; ++byte) {
            hash ^= (pixel >> (byte * 8)) & 0xFFU;
            hash *= 1099511628211ULL;
        }
    }
    return hash;
}

struct MapBitmapKey {
    std::uint64_t pixelsHash{0};
    std::uint64_t paletteHash{0};
    std::uint32_t cols{0};
    std::uint32_t rows{0};
    int zoom{1};

    bool operator==(const MapBitmapKey& other) const noexcept {
        return pixelsHash == other.pixelsHash && paletteHash == other.paletteHash &&
               cols == other.cols && rows == other.rows && zoom == other.zoom;
    }
    bool operator!=(const MapBitmapKey& other) const noexcept { return !(*this == other); }
    bool Valid() const noexcept { return cols > 0 && rows > 0 && pixelsHash != 0; }
};

// The palette affects the pixels, but the caller may hand us an already-built buffer; hashing
// the eight category colours and the background keeps the key honest for both paths.
inline std::uint64_t HashPalette(const ThemePalette& palette) noexcept {
    std::uint64_t hash = 1469598103934665603ULL;
    const auto mix = [&hash](const RgbColor& c) {
        hash ^= (static_cast<std::uint64_t>(c.r) << 16) | (static_cast<std::uint64_t>(c.g) << 8) | c.b;
        hash *= 1099511628211ULL;
    };
    for (const auto& colour : palette.clusterColors) mix(colour);
    mix(palette.panelBg);
    return hash;
}

struct MapBitmapCache {
    MapBitmapKey key{};
    std::vector<std::uint32_t> pixels; // the buffer the cached bitmap was built from
    std::uint64_t uploads{0};
    std::uint64_t hits{0};
    std::uint64_t bytesUploaded{0};

    // True when the bitmap must be (re)uploaded. A cache hit is the common case between
    // paints: the window repaints for reasons that have nothing to do with the map.
    bool NeedsUpload(const MapBitmapKey& next) const noexcept {
        return !key.Valid() || key != next;
    }
    void Record(const MapBitmapKey& next, std::vector<std::uint32_t> nextPixels) {
        key = next;
        pixels = std::move(nextPixels);
        ++uploads;
        bytesUploaded += static_cast<std::uint64_t>(key.cols) * key.rows * sizeof(std::uint32_t);
    }
    void RecordHit() noexcept { ++hits; }
    void Reset() {
        key = MapBitmapKey{};
        pixels.clear();
    }
};

// ---- incremental invalidation ------------------------------------------------

// A rectangle of cells that changed since the previous frame. Inclusive bounds, cell units.
struct DirtyRect {
    std::uint32_t col0{0};
    std::uint32_t row0{0};
    std::uint32_t col1{0};
    std::uint32_t row1{0};

    bool Empty() const noexcept { return col1 < col0 || row1 < row0; }
    std::uint64_t Cells() const noexcept {
        return Empty() ? 0 : (static_cast<std::uint64_t>(col1 - col0) + 1) *
                                   (static_cast<std::uint64_t>(row1 - row0) + 1);
    }
};

// Runs of changed cells, merged per row into as few rectangles as possible. Adjacent rows
// whose dirty columns are identical are merged into one taller rectangle, which is what the
// D2D path needs: one CopyFromMemory per rectangle instead of one per row.
inline std::vector<DirtyRect> DiffFrames(const std::vector<std::uint32_t>& before,
                                         std::uint32_t cols,
                                         std::uint32_t rows,
                                         const std::vector<std::uint32_t>& after) {
    std::vector<DirtyRect> dirty;
    const std::size_t cells = static_cast<std::size_t>(cols) * rows;
    if (cols == 0 || rows == 0) return dirty;
    if (before.size() != cells || after.size() != cells) {
        // Size changed: everything is dirty, which is the correct conservative answer.
        if (!after.empty()) dirty.push_back(DirtyRect{0, 0, cols - 1, rows - 1});
        return dirty;
    }

    std::vector<std::pair<std::uint32_t, std::uint32_t>> rowRuns(rows); // per row: first/last changed
    std::vector<bool> rowChanged(rows, false);
    for (std::uint32_t row = 0; row < rows; ++row) {
        std::uint32_t firstCol = 0;
        std::uint32_t lastCol = 0;
        bool any = false;
        const std::size_t base = static_cast<std::size_t>(row) * cols;
        for (std::uint32_t col = 0; col < cols; ++col) {
            if (before[base + col] == after[base + col]) continue;
            if (!any) {
                firstCol = col;
                any = true;
            }
            lastCol = col;
        }
        rowRuns[row] = {firstCol, lastCol};
        rowChanged[row] = any;
    }

    std::uint32_t row = 0;
    while (row < rows) {
        if (!rowChanged[row]) {
            ++row;
            continue;
        }
        const auto [firstCol, lastCol] = rowRuns[row];
        std::uint32_t end = row;
        while (end + 1 < rows && rowChanged[end + 1] && rowRuns[end + 1].first == firstCol &&
               rowRuns[end + 1].second == lastCol) {
            ++end;
        }
        dirty.push_back(DirtyRect{firstCol, row, lastCol, end});
        row = end + 1;
    }
    return dirty;
}

// Applying the rectangles to a copy of the old frame must reproduce the new frame exactly.
// The D2D path relies on this: it uploads only the dirty rectangles into the existing bitmap,
// so if this ever stopped holding, stale clusters would stay on screen.
inline bool ApplyDirtyRects(const std::vector<DirtyRect>& dirty,
                            std::uint32_t cols,
                            std::uint32_t rows,
                            const std::vector<std::uint32_t>& after,
                            std::vector<std::uint32_t>* canvas) {
    if (canvas == nullptr) return false;
    const std::size_t cells = static_cast<std::size_t>(cols) * rows;
    if (canvas->size() != cells || after.size() != cells) return false;
    for (const auto& rect : dirty) {
        if (rect.Empty()) continue;
        if (rect.col1 >= cols || rect.row1 >= rows) return false;
        for (std::uint32_t row = rect.row0; row <= rect.row1; ++row) {
            const std::size_t base = static_cast<std::size_t>(row) * cols;
            for (std::uint32_t col = rect.col0; col <= rect.col1; ++col) {
                (*canvas)[base + col] = after[base + col];
            }
        }
    }
    return true;
}

// ---- resize ------------------------------------------------------------------

// What a resize has to redo. The expensive part is re-aggregating 250k files into a grid; the
// cheap part is reallocating the bitmap. A resize that keeps the cell count - the common case,
// because the grid is sized in cells and the window is sized in pixels - must not aggregate.
struct ResizeDecision {
    bool reAggregate{false};
    bool reallocateBitmap{false};
    bool reuseCache{false};
};

inline ResizeDecision PlanResize(std::uint32_t oldCols,
                                 std::uint32_t oldRows,
                                 std::uint32_t newCols,
                                 std::uint32_t newRows,
                                 bool volumeChanged) noexcept {
    ResizeDecision decision{};
    const bool sameGrid = oldCols == newCols && oldRows == newRows;
    if (volumeChanged) {
        decision.reAggregate = true;
        decision.reallocateBitmap = true;
        return decision;
    }
    // The grid is unchanged, so the bitmap is unchanged: the picture is stretched by the draw
    // call, not rebuilt. This is the whole reason resize is allowed to be cheap.
    decision.reAggregate = !sameGrid;
    decision.reallocateBitmap = !sameGrid;
    decision.reuseCache = sameGrid;
    return decision;
}

// ---- present loop / flicker ---------------------------------------------------

// One frame of the present loop. A frame is torn when it reaches the screen before the map is
// composed - the classic white flash when a window is resized - or when two producers draw
// into the same buffer while it is being presented.
struct PresentFrame {
    bool composed{false};      // the map was fully drawn into the offscreen buffer
    bool backgroundErased{false}; // WM_ERASEBKGND let Windows paint the background first
    bool doubleBuffered{true};
    bool resized{false};
};

inline bool FrameIsTorn(const PresentFrame& frame) noexcept {
    if (frame.backgroundErased) return true;         // the flash between erase and draw
    if (!frame.doubleBuffered) return true;          // drawing straight to the window
    return !frame.composed;                          // presented before composition finished
}

struct FlickerAudit {
    int frames{0};
    int tornFrames{0};
    bool Clean() const noexcept { return frames > 0 && tornFrames == 0; }
};

// Simulates the loop over `resizes` resizes and `paintsPerResize` paints each. `composedEvery`
// models a renderer that can only finish every n-th paint (an overloaded UI thread); anything
// that presents before it finishes is torn, which is exactly what the capture on Windows shows.
inline FlickerAudit SimulateResizes(int resizes, int paintsPerResize, bool doubleBuffered,
                                    bool eraseBackground, int composedEvery = 1) {
    FlickerAudit audit{};
    if (composedEvery < 1) composedEvery = 1;
    int paint = 0;
    for (int r = 0; r < std::max(0, resizes); ++r) {
        for (int p = 0; p < std::max(1, paintsPerResize); ++p, ++paint) {
            PresentFrame frame{};
            frame.doubleBuffered = doubleBuffered;
            frame.backgroundErased = eraseBackground;
            frame.resized = (p == 0);
            frame.composed = (paint % composedEvery) == 0 || !doubleBuffered;
            ++audit.frames;
            if (FrameIsTorn(frame)) ++audit.tornFrames;
        }
    }
    return audit;
}

// ---- frame timing -------------------------------------------------------------

struct FrameTimeStats {
    double p50Ms{0.0};
    double p95Ms{0.0};
    double p99Ms{0.0};
    double maxMs{0.0};
    std::size_t samples{0};
};

inline FrameTimeStats SummariseFrameTimes(std::vector<double> samplesMs) {
    FrameTimeStats stats{};
    if (samplesMs.empty()) return stats;
    std::sort(samplesMs.begin(), samplesMs.end());
    const auto at = [&samplesMs](double fraction) {
        const std::size_t index = static_cast<std::size_t>(fraction * static_cast<double>(samplesMs.size() - 1));
        return samplesMs[index];
    };
    stats.p50Ms = at(0.50);
    stats.p95Ms = at(0.95);
    stats.p99Ms = at(0.99);
    stats.maxMs = samplesMs.back();
    stats.samples = samplesMs.size();
    return stats;
}

// One complete frame's work, as the UI thread would do it: build the pixel buffer, hash it,
// diff it against the previous frame, and apply only what changed. Returns the elapsed
// milliseconds and fills the statistics the caller accumulates.
struct FrameWork {
    double elapsedMs{0.0};
    std::vector<DirtyRect> dirty;
    std::uint64_t uploadedCells{0};
    bool uploadedWhole{false};
};

} // namespace auralite
