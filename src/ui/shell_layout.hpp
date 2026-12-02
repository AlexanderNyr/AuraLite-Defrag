#pragma once
//
// Shell layout model (P6-T01, R-024/R-087/R-091).
//
// The window used to place its controls with hand-written numbers and a hard minimum of
// 900x560 physical pixels. That minimum is a 100% number: at 200% the same content needs
// roughly twice the room, so on a 200% laptop the old code clipped the drive list and the
// tab strip instead of refusing the size. This file replaces the arithmetic with a model
// that the portable test suite can exercise at 100/125/150/200% and with 2x strings,
// because "0 clipped or overlapping controls" is only a claim if something checks it.
//
// Everything here is in device pixels and pure: no HWND, no Win32. The window converts
// DPI to a percentage once, asks for a layout, and moves windows to the rectangles it gets
// back. The same layout also answers WM_GETMINMAXINFO, so the user cannot drag the window
// into a size the content does not fit into.
//
#include "core/strings.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace auralite {

// ---- device-pixel geometry -------------------------------------------------

struct RectPx {
    int left{0};
    int top{0};
    int right{0};
    int bottom{0};

    int Width() const noexcept { return right - left; }
    int Height() const noexcept { return bottom - top; }
    bool Empty() const noexcept { return Width() <= 0 || Height() <= 0; }

    bool Overlaps(const RectPx& other) const noexcept {
        return left < other.right && other.left < right && top < other.bottom && other.top < bottom;
    }

    bool Contains(const RectPx& other) const noexcept {
        return other.left >= left && other.top >= top && other.right <= right && other.bottom <= bottom;
    }
};

struct SizePx {
    int width{0};
    int height{0};
};

// DPI percentage -> device pixels. MulDiv semantics (round half away from zero) so the
// model and the real controls agree: the window uses ::MulDiv for anything it does itself.
inline int ScaleDip(int dip, int percent) noexcept {
    if (percent <= 0) percent = 100;
    const long long scaled = static_cast<long long>(dip) * percent;
    const long long rounded = scaled >= 0 ? (scaled + 50) / 100 : (scaled - 50) / 100;
    return static_cast<int>(rounded);
}

// Same proportional estimate the settings and file-detail layouts use, so "fits" means the
// same thing everywhere. Digits are wider than average letters in Segoe UI; the estimate is
// deliberately pessimistic (no kerning credit) because a clipped label is worse than a
// slightly wide column.
inline int MeasureTextPx(std::string_view text, int emPx = 13) {
    double width = 0.0;
    for (char c : text) {
        const bool digit = c >= '0' && c <= '9';
        const bool wide = c == 'm' || c == 'w' || c == 'M' || c == 'W' || c == '@';
        width += (digit ? 0.62 : (wide ? 0.82 : 0.55)) * static_cast<double>(emPx);
    }
    return static_cast<int>(width + 0.5);
}

// ---- shell metrics ---------------------------------------------------------

// Values are DIPs at 96 dpi; the shell scales all of them.
struct ShellMetrics {
    int marginDip{4};
    int gutterDip{4};
    int driveColumnDip{240};
    int tabStripDip{28};
    int statusBarDip{23};
    int mapMinWidthDip{320};
    int mapMinHeightDip{200};
    int baseEmPx{13};
    // Room for the tab control's own padding and the two arrows it draws when the strip
    // is too narrow; fixed, not scaled, because the control draws them in pixels.
    int tabChromePx{24};
    // P6-T12: the simulation banner is a band above the two columns, so it takes height from
    // the content pane and nothing from the width. Absent when demo mode is off.
    int bannerHeightDip{30};
};

// What the shell has to show. Filled from the string table by the window and by the tests.
struct ShellContent {
    std::vector<std::string> driveColumns;  // the seven list-view headers
    std::vector<std::string> tabLabels;     // "Drive map", "File list"
    std::vector<std::string> menuLabels;    // File, Action, View, Tools, Help
    std::string statusText;                 // the elevation sentence
    // P6-T12: the simulation banner. Empty means "no banner", which is why the layout needs
    // no separate flag: there is exactly one thing that decides whether a banner is on screen,
    // and it is this string. A visible banner that says nothing cannot be constructed.
    std::string bannerText;
    int expandPercent{100};                 // 100 = normal strings, 200 = 2x expansion

    // The two tabs P6-T01 specifies. A Health tab is out of scope for v1, and this list is
    // the single place that decides which tabs exist.
    static ShellContent FromStringTable(int expandPercent = 100);
};

struct ShellLayout {
    RectPx banner;    // empty unless demo mode is active
    bool bannerVisible{false};
    RectPx driveList;
    RectPx tabs;
    RectPx content;  // the map pane or the file list: same rectangle, one is visible
    RectPx statusBar;
    int clientWidth{0};
    int clientHeight{0};
    int dpiPercent{100};
    bool fileListVisible{false};
};

// Computes the four rectangles. Sizes are clamped at zero rather than going negative, so a
// window dragged below the minimum produces a degenerate but describable layout instead of
// arithmetic underflow; ValidateShellLayout then reports it.
ShellLayout LayoutShell(int clientWidth, int clientHeight, int dpiPercent,
                        const ShellContent& content, const ShellMetrics& metrics = {});

// The smallest window whose layout passes validation at this scale and expansion. The
// window answers WM_GETMINMAXINFO with this, so the user cannot reach an invalid layout by
// dragging.
SizePx ShellMinimumSize(int dpiPercent, const ShellContent& content, const ShellMetrics& metrics = {});

// Every way the layout is wrong, in words, for the test log. Empty means "0 clipped, 0
// overlapping". Checks, in order: empty rectangles, rectangles outside the client area,
// pairwise overlap, text that does not fit its rectangle, and a content pane shorter than
// the map minimum.
std::vector<std::string> ValidateShellLayout(const ShellLayout& layout, const ShellContent& content);

// ---- text helpers shared by the validator --------------------------------

// Widest of the seven drive columns, expanded: the drive list cannot be narrower than its
// widest header, otherwise the header is clipped even though the control has room.
int DriveHeadersWidthPx(const ShellContent& content, int dpiPercent, const ShellMetrics& metrics = {});

// Width the tab strip needs for its labels plus the control's own chrome.
int TabStripWidthPx(const ShellContent& content, int dpiPercent, const ShellMetrics& metrics = {});

// Width the menu bar needs. The menu is owned by the system, so it is not one of the four
// rectangles - but a window narrower than its menu clips items, so it bounds the minimum.
int MenuBarWidthPx(const ShellContent& content, int dpiPercent, const ShellMetrics& metrics = {});

// ---- implementation --------------------------------------------------------

inline ShellContent ShellContent::FromStringTable(int expandPercent) {
    ShellContent content{};
    content.driveColumns = {"Volume", "FS", "Media", "Capacity", "Free", "Fragmented", "Status"};
    content.menuLabels = {"File", "Action", "View", "Tools", "Help"};
    content.tabLabels = {std::string(StringTable::Lookup("IDS_TAB_DRIVE_MAP")),
                         std::string(StringTable::Lookup("IDS_TAB_FILE_LIST"))};
    content.statusText = std::string(StringTable::Lookup("IDS_ELEVATION_REQUIRED"));
    content.expandPercent = expandPercent > 0 ? expandPercent : 100;
    return content;
}

inline int DriveHeadersWidthPx(const ShellContent& content, int dpiPercent, const ShellMetrics& metrics) {
    const int em = ScaleDip(metrics.baseEmPx, dpiPercent);
    // Every column is at least as wide as its own header, expanded.
    int widest = 0;
    for (const auto& column : content.driveColumns) {
        const int needed = MeasureTextPx(column, em) * content.expandPercent / 100;
        widest = std::max(widest, needed);
    }
    return widest;
}

inline int TabStripWidthPx(const ShellContent& content, int dpiPercent, const ShellMetrics& metrics) {
    const int em = ScaleDip(metrics.baseEmPx, dpiPercent);
    int total = metrics.tabChromePx;
    for (const auto& label : content.tabLabels) {
        // Tab labels are drawn with padding on both sides.
        total += MeasureTextPx(label, em) * content.expandPercent / 100 + ScaleDip(16, dpiPercent);
    }
    return total;
}

inline int MenuBarWidthPx(const ShellContent& content, int dpiPercent, const ShellMetrics& metrics) {
    const int em = ScaleDip(metrics.baseEmPx, dpiPercent);
    int total = 2 * ScaleDip(metrics.marginDip, dpiPercent);
    for (const auto& label : content.menuLabels) {
        // Menu items carry their own padding and the bar has a little slack on each side.
        total += MeasureTextPx(label, em) * content.expandPercent / 100 + ScaleDip(16, dpiPercent);
    }
    return total;
}

inline SizePx ShellMinimumSize(int dpiPercent, const ShellContent& content, const ShellMetrics& metrics) {
    const int margin = ScaleDip(metrics.marginDip, dpiPercent);
    const int gutter = ScaleDip(metrics.gutterDip, dpiPercent);
    const int driveColumn = ScaleDip(metrics.driveColumnDip, dpiPercent);
    const int tabStrip = ScaleDip(metrics.tabStripDip, dpiPercent);
    const int statusBar = ScaleDip(metrics.statusBarDip, dpiPercent);

    const int em = ScaleDip(metrics.baseEmPx, dpiPercent);
    const int leftNeeded = std::max(driveColumn, DriveHeadersWidthPx(content, dpiPercent, metrics) + gutter);
    const int rightNeeded = std::max(ScaleDip(metrics.mapMinWidthDip, dpiPercent),
                                     TabStripWidthPx(content, dpiPercent, metrics));

    // Three independent demands on the width: the two columns side by side, the menu bar
    // (which spans the window and is owned by the system) and the status bar text (which
    // spans the window too). The minimum is the largest of them, so one pixel less fails
    // exactly one check - the floor is tight, not decorative.
    const int columnsWidth = margin + leftNeeded + gutter + rightNeeded + margin;
    const int menuWidth = MenuBarWidthPx(content, dpiPercent, metrics);
    const int statusWidth = MeasureTextPx(content.statusText, em) * content.expandPercent / 100 + 2 * margin;

    // The banner spans the window, so its sentence is a fourth independent demand on the
    // width. Leaving it out is how a "persistent" banner ends up with an ellipsis in the
    // middle of the one sentence it exists to say.
    const int bannerWidth = content.bannerText.empty()
                                ? 0
                                : MeasureTextPx(content.bannerText, em) * content.expandPercent / 100 +
                                      2 * margin + 2 * ScaleDip(8, dpiPercent);

    SizePx size{};
    size.width = std::max({columnsWidth, menuWidth, statusWidth, bannerWidth});
    const int banner = content.bannerText.empty()
                           ? 0
                           : ScaleDip(metrics.bannerHeightDip, dpiPercent) + gutter;
    size.height = margin + banner + tabStrip + gutter + ScaleDip(metrics.mapMinHeightDip, dpiPercent) +
                  margin + statusBar;
    return size;
}

inline ShellLayout LayoutShell(int clientWidth, int clientHeight, int dpiPercent,
                               const ShellContent& content, const ShellMetrics& metrics) {
    ShellLayout layout{};
    layout.clientWidth = clientWidth;
    layout.clientHeight = clientHeight;
    layout.dpiPercent = dpiPercent;

    const int margin = ScaleDip(metrics.marginDip, dpiPercent);
    const int gutter = ScaleDip(metrics.gutterDip, dpiPercent);
    const int statusBar = ScaleDip(metrics.statusBarDip, dpiPercent);
    const int tabStrip = ScaleDip(metrics.tabStripDip, dpiPercent);
    const int driveColumn = std::max(ScaleDip(metrics.driveColumnDip, dpiPercent),
                                     DriveHeadersWidthPx(content, dpiPercent, metrics) + gutter);

    // The status bar is a real control that sizes itself; the model keeps its own copy so
    // the four rectangles always add up to the client area without overlap.
    layout.statusBar = RectPx{0, std::max(0, clientHeight - statusBar), clientWidth, clientHeight};
    const int bodyBottom = std::max(0, clientHeight - statusBar);

    // The banner spans the window above both columns: it must be impossible to miss, and a
    // strip that hides inside one pane is exactly the kind of thing a user stops seeing.
    int top = margin;
    if (!content.bannerText.empty()) {
        const int bannerHeight = ScaleDip(metrics.bannerHeightDip, dpiPercent);
        layout.banner = RectPx{margin, margin, std::max(margin, clientWidth - margin), margin + bannerHeight};
        layout.bannerVisible = true;
        top = layout.banner.bottom + gutter;
    }

    layout.driveList = RectPx{margin, top, std::max(margin, margin + driveColumn),
                              std::max(top, bodyBottom - margin)};

    const int rightX = layout.driveList.right + gutter;
    const int rightWidth = std::max(0, clientWidth - rightX - margin);
    layout.tabs = RectPx{rightX, top, rightX + rightWidth, top + tabStrip};

    const int contentTop = top + tabStrip + gutter;
    layout.content = RectPx{rightX, contentTop, rightX + rightWidth, std::max(contentTop, bodyBottom - margin)};
    return layout;
}

inline std::vector<std::string> ValidateShellLayout(const ShellLayout& layout, const ShellContent& content) {
    std::vector<std::string> problems;
    const int dpi = layout.dpiPercent;
    const int em = ScaleDip(13, dpi);
    const auto scaleNote = [&](int expected, int actual) {
        return std::to_string(actual) + " px, need " + std::to_string(expected) + " px";
    };

    // 1. Nothing degenerate.
    const struct {
        const char* name;
        const RectPx* rect;
    } parts[] = {{"drive list", &layout.driveList},
                 {"tab strip", &layout.tabs},
                 {"content pane", &layout.content},
                 {"status bar", &layout.statusBar}};
    if (layout.bannerVisible && layout.banner.Empty()) {
        problems.emplace_back("simulation banner is visible but has no height");
    }
    for (const auto& part : parts) {
        if (part.rect->Empty()) {
            problems.emplace_back(std::string(part.name) + " is empty (" + std::to_string(part.rect->Width()) +
                                  "x" + std::to_string(part.rect->Height()) + ")");
        }
    }

    // 2. Nothing outside the client area - this is the clipping criterion.
    const RectPx clientArea{0, 0, layout.clientWidth, layout.clientHeight};
    if (layout.bannerVisible && !layout.banner.Empty() && !clientArea.Contains(layout.banner)) {
        problems.emplace_back("simulation banner leaves the client area");
    }
    if (layout.bannerVisible && !layout.banner.Empty()) {
        for (const auto& part : parts) {
            if (!part.rect->Empty() && layout.banner.Overlaps(*part.rect)) {
                problems.emplace_back(std::string("simulation banner overlaps ") + part.name);
            }
        }
        // The banner text is measured like every other label, at the expansion the shell is
        // being validated with - a banner is the one string whose being clipped defeats the
        // purpose of drawing it.
        const int bannerNeeded = MeasureTextPx(content.bannerText, em) * content.expandPercent / 100 +
                                 2 * ScaleDip(8, dpi);
        if (layout.banner.Width() < bannerNeeded) {
            problems.emplace_back("simulation banner text clipped: " +
                                  scaleNote(bannerNeeded, layout.banner.Width()));
        }
    }
    for (const auto& part : parts) {
        if (!part.rect->Empty() && !clientArea.Contains(*part.rect)) {
            problems.emplace_back(std::string(part.name) + " leaves the client area (" +
                                  std::to_string(layout.clientWidth) + "x" +
                                  std::to_string(layout.clientHeight) + ")");
        }
    }

    // 3. Nothing on top of anything else.
    for (std::size_t i = 0; i < std::size(parts); ++i) {
        for (std::size_t j = i + 1; j < std::size(parts); ++j) {
            if (!parts[i].rect->Empty() && parts[i].rect->Overlaps(*parts[j].rect)) {
                problems.emplace_back(std::string(parts[i].name) + " overlaps " + parts[j].name);
            }
        }
    }

    // 4. Text fits. 2x expansion is measured, not assumed.
    const int driveNeeded = DriveHeadersWidthPx(content, dpi);
    if (layout.driveList.Width() < driveNeeded) {
        problems.emplace_back("drive list header clipped: " + scaleNote(driveNeeded, layout.driveList.Width()));
    }
    const int tabsNeeded = TabStripWidthPx(content, dpi);
    if (layout.tabs.Width() < tabsNeeded) {
        problems.emplace_back("tab strip clipped: " + scaleNote(tabsNeeded, layout.tabs.Width()));
    }
    // The status sentence spans the whole window and keeps a margin at both ends; the
    // minimum is computed with the same padding, so the floor stays tight to one pixel.
    const int statusNeeded = MeasureTextPx(content.statusText, em) * content.expandPercent / 100 +
                             2 * ScaleDip(4, dpi);
    if (layout.statusBar.Width() < statusNeeded) {
        problems.emplace_back("status bar text clipped: " + scaleNote(statusNeeded, layout.statusBar.Width()));
    }

    // 5. The menu bar fits: it is drawn by the system above the client area, so a window
    // narrower than its items clips them without any rectangle overlapping.
    const int menuNeeded = MenuBarWidthPx(content, dpi);
    if (layout.clientWidth < menuNeeded) {
        problems.emplace_back("menu bar clipped: " + scaleNote(menuNeeded, layout.clientWidth));
    }

    // 6. The content pane keeps its own minimum in both directions; a map squeezed to 40 px
    // is not a map, and a 320 DIP map needs 640 px at 200%.
    if (layout.content.Height() < ScaleDip(200, dpi)) {
        problems.emplace_back("content pane shorter than the map minimum: " +
                              scaleNote(ScaleDip(200, dpi), layout.content.Height()));
    }
    if (layout.content.Width() < ScaleDip(320, dpi)) {
        problems.emplace_back("content pane narrower than the map minimum: " +
                              scaleNote(ScaleDip(320, dpi), layout.content.Width()));
    }
    return problems;
}

} // namespace auralite
