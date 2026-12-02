#pragma once

#include "reporting/cluster_aggregator.hpp"
#include "reporting/statistics.hpp"
#include "ui/map_render_plan.hpp"
#include "ui/theme.hpp"

#ifdef _WIN32
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#endif

namespace auralite {

class D2DRenderer {
public:
    D2DRenderer() = default;
    ~D2DRenderer();

#ifdef _WIN32
    HRESULT Initialize(HWND hwnd);
    void Resize(UINT width, UINT height);
    void DiscardResources();
    // P7-T02: returns false when the frame was served from the cache (nothing changed), which
    // is the common case and the reason a hover does not re-upload 90 000 cells.
    bool RenderClusterMap(HWND hwnd,
                          const ClusterGrid& grid,
                          const ThemePalette& palette,
                          const std::wstring& bannerText,
                          int zoomFactor,
                          std::uint32_t bytesPerCluster = 4096);
    ID2D1Factory* Factory() const noexcept { return factory_; }

    // What the last frame actually did. The window prints it in the About box and the perf
    // gate reads it, because "only the dirty rectangles were uploaded" is a claim like any
    // other and needs a number behind it.
    struct Stats {
        std::uint64_t frames{0};
        std::uint64_t uploads{0};
        std::uint64_t cacheHits{0};
        std::uint64_t dirtyRects{0};
        std::uint64_t uploadedCells{0};
        std::uint64_t totalCells{0};
        bool lastWholeUpload{false};
    };
    const Stats& LastStats() const noexcept { return stats_; }
#endif

private:
#ifdef _WIN32
    HRESULT EnsureDeviceResources(HWND hwnd);
    static D2D1_COLOR_F ToD2D(RgbColor c) noexcept;

    ID2D1Factory* factory_{nullptr};
    IDWriteFactory* dwriteFactory_{nullptr};
    IDWriteTextFormat* textFormat_{nullptr};
    ID2D1HwndRenderTarget* hwndTarget_{nullptr};
    ID2D1BitmapRenderTarget* backBuffer_{nullptr}; // Double-buffered offscreen bitmap (R-075)
    // P7-T02: the map bitmap is kept between frames and updated by dirty rectangles instead of
    // being rebuilt per paint.
    ID2D1Bitmap* mapBitmap_{nullptr};
    MapBitmapCache cache_{};
    Stats stats_{};
#endif
};

} // namespace auralite
