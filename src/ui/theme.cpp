#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>

namespace auralite {

namespace {
double LinearizeChannel(std::uint8_t v) noexcept {
    const double s = static_cast<double>(v) / 255.0;
    return s <= 0.03928 ? (s / 12.92) : std::pow((s + 0.055) / 1.055, 2.4);
}

double RelativeLuminance(RgbColor c) noexcept {
    return 0.2126 * LinearizeChannel(c.r) +
           0.7152 * LinearizeChannel(c.g) +
           0.0722 * LinearizeChannel(c.b);
}
} // namespace

double ComputeContrastRatio(RgbColor a, RgbColor b) noexcept {
    const double l1 = RelativeLuminance(a);
    const double l2 = RelativeLuminance(b);
    const double hi = std::max(l1, l2);
    const double lo = std::min(l1, l2);
    return (hi + 0.05) / (lo + 0.05);
}

ThemePalette GetThemePalette(ThemeMode mode) noexcept {
    ThemePalette p{};
    p.mode = mode;
    if (mode == ThemeMode::Dark) {
        p.windowBg = {15, 23, 42};       // #0F172A
        p.panelBg = {30, 41, 59};        // #1E293B
        p.textPrimary = {241, 245, 249}; // #F1F5F9 (contrast > 13:1)
        p.textSecondary = {148, 163, 184}; // #94A3B8 (contrast > 5.5:1)
        p.border = {51, 65, 85};
        p.accent = {56, 189, 248};
        p.warningBg = {120, 53, 15};
        p.warningText = {254, 243, 199};
        p.selectionBg = {29, 78, 216};     // #1D4ED8
        p.selectionText = {239, 246, 255}; // #EFF6FF (contrast > 8:1 on the selection)
        p.statusBg = {30, 41, 59};
        p.statusText = {226, 232, 240};
        p.clusterColors = {{
            {30, 41, 59},    // Free
            {56, 189, 248},  // UsedContiguous
            {239, 68, 68},   // Fragmented
            {100, 116, 139}, // UnmovableSystem
            {167, 139, 250}, // MftZone
            {124, 58, 237},  // Mft
            {148, 163, 184},  // Excluded (was #475569: 2.4:1 on the pane, below the 3:1 floor)
            {250, 204, 21},  // SelectedFile
            {16, 185, 129},  // BeingProcessed
        }};
    } else {
        p.windowBg = {248, 250, 252};    // #F8FAFC
        p.panelBg = {255, 255, 255};     // #FFFFFF
        p.textPrimary = {15, 23, 42};    // #0F172A (contrast > 15:1)
        p.textSecondary = {71, 85, 105}; // #475569 (contrast > 6.5:1)
        p.border = {203, 213, 225};
        p.accent = {2, 132, 199};
        p.warningBg = {254, 243, 199};
        p.warningText = {120, 53, 15};
        p.selectionBg = {219, 234, 254}; // #DBEAFE
        p.selectionText = {15, 23, 42};  // #0F172A (contrast > 12:1)
        p.statusBg = {241, 245, 249};
        p.statusText = {30, 41, 59};
        p.clusterColors = {{
            {241, 245, 249}, // Free
            {3, 105, 161},   // UsedContiguous (was #0EA5E9: 2.6:1 on the pane)
            {220, 38, 38},   // Fragmented
            {100, 116, 139}, // UnmovableSystem
            {124, 58, 237},  // MftZone (was #C4B5FD: 1.8:1 on the pane)
            {109, 40, 217},  // Mft
            {100, 116, 139}, // Excluded (was #94A3B8: 2.5:1 on the pane)
            {161, 98, 7},    // SelectedFile (was #EAB308: 1.8:1 on the pane)
            {5, 150, 105},   // BeingProcessed
        }};
    }
    return p;
}

ThemePalette GetHighContrastPalette(const SystemThemeColors& system) noexcept {
    ThemePalette p{};
    p.mode = ThemeMode::Light; // the mode is irrelevant here; the flag below says so
    p.highContrast = true;
    p.windowBg = system.window;
    // Every surface uses the same background: in high contrast a second "panel" shade is
    // exactly the subtle difference the mode exists to remove.
    p.panelBg = system.window;
    p.textPrimary = system.windowText;
    p.textSecondary = system.grayText;
    p.border = system.windowText;
    p.accent = system.highlight;
    p.warningBg = system.window;
    p.warningText = system.windowText;
    p.selectionBg = system.highlight;
    // Windows' own default pair is #0078D7 with white text, which is 4.4989:1 - a hair under
    // the 4.5 floor. Rather than invent a third colour in a mode whose point is "use my
    // colours", take whichever of the two system text colours reads better on the highlight.
    const bool highlightTextBetter = ComputeContrastRatio(system.highlightText, system.highlight) >=
                                     ComputeContrastRatio(system.windowText, system.highlight);
    p.selectionText = highlightTextBetter ? system.highlightText : system.windowText;
    p.statusBg = system.buttonFace;
    p.statusText = system.buttonText;

    // The map cannot rely on hue in high contrast, so it collapses to four system colours and
    // the legend carries the meaning. A user who ran the map by colour alone would be lost
    // either way; a user with the mode on gets the strongest distinction the system offers.
    p.clusterColors = {{
        system.window,        // Free
        system.windowText,    // UsedContiguous
        system.highlight,     // Fragmented
        system.grayText,      // UnmovableSystem
        system.grayText,      // MftZone
        system.windowText,    // Mft
        system.grayText,      // Excluded
        system.highlight,     // SelectedFile
        system.buttonText,    // BeingProcessed (the button text colour is the fourth
                              // system colour, so it is never the window background)
    }};
    return p;
}

ThemePalette ResolveThemePalette(ThemeMode mode, bool systemHighContrast,
                                 const SystemThemeColors& system) noexcept {
    if (systemHighContrast) return GetHighContrastPalette(system);
    return GetThemePalette(mode);
}

} // namespace auralite
