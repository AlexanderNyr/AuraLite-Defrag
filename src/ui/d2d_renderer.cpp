#include "ui/d2d_renderer.hpp"

#ifdef _WIN32
#include <array>
#include <dxgiformat.h>
#endif

namespace auralite {

D2DRenderer::~D2DRenderer() {
#ifdef _WIN32
    DiscardResources();
    if (textFormat_) { textFormat_->Release(); textFormat_ = nullptr; }
    if (dwriteFactory_) { dwriteFactory_->Release(); dwriteFactory_ = nullptr; }
    if (factory_) { factory_->Release(); factory_ = nullptr; }
#endif
}

#ifdef _WIN32

D2D1_COLOR_F D2DRenderer::ToD2D(RgbColor c) noexcept {
    return D2D1::ColorF(static_cast<float>(c.r) / 255.0f,
                        static_cast<float>(c.g) / 255.0f,
                        static_cast<float>(c.b) / 255.0f,
                        1.0f);
}

HRESULT D2DRenderer::Initialize(HWND hwnd) {
    HRESULT hr = ::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &factory_);
    if (FAILED(hr)) return hr;
    hr = ::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                               reinterpret_cast<IUnknown**>(&dwriteFactory_));
    if (SUCCEEDED(hr) && dwriteFactory_) {
        dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr,
                                         DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-US", &textFormat_);
    }
    return EnsureDeviceResources(hwnd);
}

HRESULT D2DRenderer::EnsureDeviceResources(HWND hwnd) {
    if (hwndTarget_) return S_OK;
    if (!factory_) return E_FAIL;
    RECT rc{};
    ::GetClientRect(hwnd, &rc);
    D2D1_SIZE_U size = D2D1::SizeU(
        static_cast<UINT32>(rc.right - rc.left > 0 ? rc.right - rc.left : 1),
        static_cast<UINT32>(rc.bottom - rc.top > 0 ? rc.bottom - rc.top : 1));
    HRESULT hr = factory_->CreateHwndRenderTarget(
        D2D1::RenderTargetProperties(),
        D2D1::HwndRenderTargetProperties(hwnd, size),
        &hwndTarget_);
    if (SUCCEEDED(hr) && hwndTarget_) {
        hr = hwndTarget_->CreateCompatibleRenderTarget(&backBuffer_);
    }
    return hr;
}

void D2DRenderer::DiscardResources() {
    if (mapBitmap_) { mapBitmap_->Release(); mapBitmap_ = nullptr; }
    cache_.Reset();
    if (backBuffer_) { backBuffer_->Release(); backBuffer_ = nullptr; }
    if (hwndTarget_) { hwndTarget_->Release(); hwndTarget_ = nullptr; }
}

void D2DRenderer::Resize(UINT width, UINT height) {
    if (!hwndTarget_) return;
    hwndTarget_->Resize(D2D1::SizeU(width > 0 ? width : 1, height > 0 ? height : 1));
    // P7-T02: the offscreen buffer is the window's size, so it must be recreated; the *map*
    // bitmap is the grid's size and survives a resize untouched. Rebuilding it here was the
    // reason a resize cost a full re-upload.
    if (backBuffer_) { backBuffer_->Release(); backBuffer_ = nullptr; }
    hwndTarget_->CreateCompatibleRenderTarget(&backBuffer_);
}

bool D2DRenderer::RenderClusterMap(HWND hwnd,
                                   const ClusterGrid& grid,
                                   const ThemePalette& palette,
                                   const std::wstring& bannerText,
                                   int zoomFactor,
                                   std::uint32_t bytesPerCluster) {
    if (FAILED(EnsureDeviceResources(hwnd)) || !hwndTarget_) return false;
    ID2D1RenderTarget* rt = backBuffer_ ? static_cast<ID2D1RenderTarget*>(backBuffer_)
                                        : static_cast<ID2D1RenderTarget*>(hwndTarget_);

    const D2D1_SIZE_F sz = rt->GetSize();
    rt->BeginDraw();
    rt->Clear(ToD2D(palette.panelBg));

    float topOffset = 8.0f;
    if (!bannerText.empty() && textFormat_) {
        ID2D1SolidColorBrush* warnBg = nullptr;
        ID2D1SolidColorBrush* warnTxt = nullptr;
        rt->CreateSolidColorBrush(ToD2D(palette.warningBg), &warnBg);
        rt->CreateSolidColorBrush(ToD2D(palette.warningText), &warnTxt);
        if (warnBg && warnTxt) {
            D2D1_RECT_F bRect = D2D1::RectF(8.0f, 6.0f, sz.width - 8.0f, 30.0f);
            rt->FillRectangle(bRect, warnBg);
            rt->DrawText(bannerText.c_str(), static_cast<UINT32>(bannerText.size()),
                         textFormat_, D2D1::RectF(14.0f, 8.0f, sz.width - 14.0f, 28.0f), warnTxt);
            topOffset = 36.0f;
        }
        if (warnBg) warnBg->Release();
        if (warnTxt) warnTxt->Release();
    }

    bool servedFromCache = false;
    if (grid.cols > 0 && grid.rows > 0 && !grid.cells.empty()) {
        // P7-T02: one bitmap upload instead of one FillRectangle per cell, and - more
        // importantly - no upload at all when nothing changed. The cache key is the grid's
        // revision, the palette, the grid size and the zoom: an integer compare. Hovering,
        // focus changes and timer repaints therefore cost one DrawBitmap.
        MapBitmapKey key{};
        key.pixelsHash = grid.revision != 0 ? grid.revision : HashPixels(cache_.pixels);
        key.paletteHash = HashPalette(palette);
        key.cols = grid.cols;
        key.rows = grid.rows;
        key.zoom = zoomFactor;

        std::array<std::uint32_t, kClusterCategoryCount> paletteAbgr{};
        for (std::size_t i = 0; i < kClusterCategoryCount; ++i) {
            const RgbColor c = palette.clusterColors[i];
            paletteAbgr[i] = 0xFF000000U | (static_cast<std::uint32_t>(c.r) << 16) |
                             (static_cast<std::uint32_t>(c.g) << 8) |
                             static_cast<std::uint32_t>(c.b);
        }
        const RgbColor bg = palette.panelBg;
        const std::uint32_t bgAbgr = 0xFF000000U | (static_cast<std::uint32_t>(bg.r) << 16) |
                                     (static_cast<std::uint32_t>(bg.g) << 8) |
                                     static_cast<std::uint32_t>(bg.b);

        const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            96.0f, 96.0f);

        const bool needUpload = mapBitmap_ == nullptr || cache_.NeedsUpload(key);
        if (needUpload) {
            auto pixels = ClusterAggregator::BuildPixelBuffer(grid, paletteAbgr, bgAbgr);
            stats_.totalCells = pixels.size();

            if (mapBitmap_ == nullptr || cache_.key.cols != key.cols || cache_.key.rows != key.rows) {
                // Size changed (or first frame): one bitmap, one full upload.
                if (mapBitmap_) { mapBitmap_->Release(); mapBitmap_ = nullptr; }
                rt->CreateBitmap(D2D1::SizeU(key.cols, key.rows), pixels.data(),
                                 key.cols * sizeof(std::uint32_t), props, &mapBitmap_);
                stats_.lastWholeUpload = true;
                stats_.uploadedCells = pixels.size();
                stats_.dirtyRects = 1;
            } else {
                // Same size: upload only the rectangles that changed. A defragmentation paints
                // a handful of cells per frame, not ninety thousand.
                const auto dirty = DiffFrames(cache_.pixels, key.cols, key.rows, pixels);
                stats_.dirtyRects = dirty.size();
                stats_.lastWholeUpload = dirty.empty();
                std::uint64_t cells = 0;
                for (const auto& rect : dirty) {
                    const D2D1_RECT_U sub = D2D1::RectU(rect.col0, rect.row0, rect.col1 + 1, rect.row1 + 1);
                    const std::uint32_t* src =
                        pixels.data() + static_cast<std::size_t>(rect.row0) * key.cols + rect.col0;
                    mapBitmap_->CopyFromMemory(&sub, src, key.cols * sizeof(std::uint32_t));
                    cells += rect.Cells();
                }
                stats_.uploadedCells = cells;
            }
            cache_.Record(key, std::move(pixels));
            ++stats_.uploads;
        } else {
            ++stats_.cacheHits;
            cache_.RecordHit();
            servedFromCache = true;
        }
        ++stats_.frames;

        // Fall back to the per-cell path only if the bitmap could not be created at all.
        if (mapBitmap_ == nullptr) {
            const std::uint32_t visCols = std::max(1U, grid.cols / static_cast<std::uint32_t>(std::max(1, zoomFactor)));
            const std::uint32_t visRows = std::max(1U, grid.rows / static_cast<std::uint32_t>(std::max(1, zoomFactor)));
            const float cellW = (sz.width - 16.0f) / static_cast<float>(visCols);
            const float cellH = (sz.height - topOffset - 28.0f) / static_cast<float>(visRows);
            std::array<ID2D1SolidColorBrush*, kClusterCategoryCount> brushes{};
            for (std::size_t i = 0; i < kClusterCategoryCount; ++i) {
                rt->CreateSolidColorBrush(ToD2D(palette.clusterColors[i]), &brushes[i]);
            }
            for (std::uint32_t r = 0; r < visRows; ++r) {
                for (std::uint32_t c = 0; c < visCols; ++c) {
                    const auto* cell = grid.CellAt(c, r);
                    if (!cell) continue;
                    auto* br = brushes[static_cast<std::size_t>(cell->dominant)];
                    if (!br) continue;
                    const float x0 = 8.0f + static_cast<float>(c) * cellW;
                    const float y0 = topOffset + static_cast<float>(r) * cellH;
                    rt->FillRectangle(D2D1::RectF(x0, y0, x0 + cellW - 0.5f, y0 + cellH - 0.5f), br);
                }
            }
            for (auto* b : brushes) {
                if (b) b->Release();
            }
        } else {
            const float pad = 8.0f;
            const float labelsY = sz.height - 22.0f; // the axis strip under the map
            const float mapW = (sz.width - 2.0f * pad) > 10.0f ? (sz.width - 2.0f * pad) : 10.0f;
            const float mapH = (labelsY - topOffset - 4.0f) > 10.0f ? (labelsY - topOffset - 4.0f) : 10.0f;
            rt->DrawBitmap(mapBitmap_, D2D1::RectF(pad, topOffset, pad + mapW, topOffset + mapH),
                           D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);

            // P7-T02: LCN axis labels. A zoomable map without coordinates is a picture.
            if (textFormat_) {
                const MapGeometry geometry(grid.totalClusters, static_cast<int>(grid.cols),
                                           static_cast<int>(grid.rows),
                                           std::max(1, zoomFactor), 0);
                const auto labels = BuildLcnAxisLabels(geometry, bytesPerCluster, 5);
                ID2D1SolidColorBrush* labelBrush = nullptr;
                rt->CreateSolidColorBrush(ToD2D(palette.textSecondary), &labelBrush);
                if (labelBrush) {
                    for (const auto& label : labels) {
                        const std::wstring text(label.text.begin(), label.text.end());
                        const float centre = pad + mapW * static_cast<float>(label.fraction);
                        const float half = 24.0f;
                        const float left = std::min(std::max(centre - half, pad), pad + mapW - 2.0f * half);
                        rt->DrawText(text.c_str(), static_cast<UINT32>(text.size()), textFormat_,
                                     D2D1::RectF(left, labelsY, left + 2.0f * half, labelsY + 18.0f),
                                     labelBrush);
                    }
                    labelBrush->Release();
                }
            }
        }
    }

    HRESULT hr = rt->EndDraw();
    if (backBuffer_) {
        ID2D1Bitmap* bmp = nullptr;
        if (SUCCEEDED(backBuffer_->GetBitmap(&bmp)) && bmp) {
            hwndTarget_->BeginDraw();
            hwndTarget_->DrawBitmap(bmp, D2D1::RectF(0, 0, sz.width, sz.height));
            hr = hwndTarget_->EndDraw();
            bmp->Release();
        }
    }
    if (hr == D2DERR_RECREATE_TARGET) {
        DiscardResources();
    }
    return !servedFromCache;
}

#endif

} // namespace auralite
