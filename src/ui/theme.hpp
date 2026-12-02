#pragma once

#include "core/config.hpp"
#include "core/types.hpp"

#include <array>
#include <cstdint>

namespace auralite {

struct RgbColor {
    std::uint8_t r{0};
    std::uint8_t g{0};
    std::uint8_t b{0};
};

struct ThemePalette {
    ThemeMode mode{ThemeMode::Light};
    bool highContrast{false};
    RgbColor windowBg;
    RgbColor panelBg;
    RgbColor textPrimary;
    RgbColor textSecondary;
    RgbColor border;
    RgbColor accent;
    RgbColor warningBg;
    RgbColor warningText;
    // Selection and status-bar pairs. They exist as tokens of their own because a selected
    // row is a different contrast problem from an unselected one: the highlight colour is
    // the one place where "primary text on panel" says nothing about readability.
    RgbColor selectionBg;
    RgbColor selectionText;
    RgbColor statusBg;
    RgbColor statusText;
    // 9 cluster map category colors ordered by ClusterCategory (0..8)
    std::array<RgbColor, kClusterCategoryCount> clusterColors;
};

// The seven colours Windows reports that a themed application may not invent: in high
// contrast mode the user has already chosen them, and honouring the choice is the whole
// point of the mode.
struct SystemThemeColors {
    RgbColor window{255, 255, 255};
    RgbColor windowText{0, 0, 0};
    RgbColor highlight{0, 120, 215};
    RgbColor highlightText{255, 255, 255};
    RgbColor grayText{109, 109, 109};
    RgbColor buttonFace{240, 240, 240};
    RgbColor buttonText{0, 0, 0};
};

ThemePalette GetThemePalette(ThemeMode mode) noexcept;

// High contrast does not mean "the dark theme with more contrast": it means the operating
// system's colours, which the user picked for their own reasons (often a medical one). The
// palette below is a mapping, not a design.
ThemePalette GetHighContrastPalette(const SystemThemeColors& system) noexcept;

// What the window asks for: the configured mode, whether the system is in high contrast, and
// the system colours to use when it is.
ThemePalette ResolveThemePalette(ThemeMode mode, bool systemHighContrast,
                                 const SystemThemeColors& system) noexcept;

double ComputeContrastRatio(RgbColor a, RgbColor b) noexcept;

} // namespace auralite
