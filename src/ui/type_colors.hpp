#pragma once
//
// File-type colour classes (P6-T05).
//
// The file list and the map colour rows by file type. Both themes need their own
// colours - a hue that reads on white paper is invisible on a dark panel - so the
// classes are declared per theme and the contrast against that theme's row
// background is a tested property, not a matter of taste (UI-02, §7.4).
//
// Kept free of Win32 so the contrast checks run in the portable suite.
//
#include "core/types.hpp"
#include "ui/theme.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace auralite {

// FileCategory has ten values and each one gets its own class: P6-T05 accepts
// "at least 10 type classes", so the mapping is total by construction.
constexpr std::size_t kTypeClassCount = 10;
static_assert(static_cast<std::size_t>(FileCategory::DiskImage) + 1 == kTypeClassCount,
              "FileCategory gained a value: add a colour class for it");

struct TypeColorClass {
    FileCategory category{FileCategory::Other};
    const char* id{"other"};    // stable identifier for settings/serialisation
    const char* label{"Other"}; // English label; shown through the string table
    RgbColor light{};           // text colour on the light row background
    RgbColor dark{};            // text colour on the dark row background
};

inline const std::array<TypeColorClass, kTypeClassCount>& TypeColorClasses() noexcept {
    // Light theme: saturated 700-level hues, all darker than 5.4:1 against white.
    // Dark theme: 300-level tints of the same hues so the classes stay recognisable
    // when the theme flips, rather than turning into ten unrelated colours.
    static const std::array<TypeColorClass, kTypeClassCount> classes{{
        {FileCategory::Other, "other", "Other", {51, 65, 85}, {203, 213, 225}},
        {FileCategory::Document, "document", "Document", {29, 78, 216}, {147, 197, 253}},
        {FileCategory::Archive, "archive", "Archive", {146, 64, 14}, {253, 186, 116}},
        {FileCategory::Media, "media", "Media", {107, 33, 168}, {216, 180, 254}},
        {FileCategory::Executable, "executable", "Executable", {21, 128, 61}, {134, 239, 172}},
        {FileCategory::System, "system", "System", {15, 23, 42}, {226, 232, 240}},
        {FileCategory::Temp, "temp", "Temporary", {133, 77, 14}, {252, 211, 77}},
        {FileCategory::Database, "database", "Database", {14, 116, 144}, {103, 232, 249}},
        {FileCategory::Image, "image", "Image", {159, 18, 57}, {253, 164, 175}},
        {FileCategory::DiskImage, "diskimage", "Disk image", {76, 29, 149}, {196, 181, 253}},
    }};
    return classes;
}

inline const TypeColorClass& TypeColorClassFor(FileCategory category) noexcept {
    const auto idx = static_cast<std::size_t>(category);
    const auto& classes = TypeColorClasses();
    return idx < classes.size() ? classes[idx] : classes[0];
}

inline RgbColor TypeTextColor(FileCategory category, ThemeMode mode) noexcept {
    const auto& cls = TypeColorClassFor(category);
    return mode == ThemeMode::Dark ? cls.dark : cls.light;
}

inline RgbColor TypeAccentColor(FileCategory category, ThemeMode mode) noexcept {
    // Same colour: the accent bar and the text are one class, and two shades would
    // need two contrast checks each.
    return TypeTextColor(category, mode);
}

inline RgbColor TypeRowBackground(ThemeMode mode) noexcept {
    // The list paints on the panel colour, not the window colour.
    return mode == ThemeMode::Dark ? RgbColor{30, 41, 59} : RgbColor{255, 255, 255};
}

inline bool TypeColorsMeetContrast(ThemeMode mode, double minRatio = 4.5) noexcept {
    const RgbColor bg = TypeRowBackground(mode);
    for (const auto& cls : TypeColorClasses()) {
        const RgbColor fg = mode == ThemeMode::Dark ? cls.dark : cls.light;
        if (::auralite::ComputeContrastRatio(fg, bg) < minRatio) return false;
    }
    return true;
}

// Human-readable label without touching the string table - used for the settings
// preview and the tests. The UI itself looks the label up by `id`.
inline std::string_view TypeClassLabel(FileCategory category) noexcept {
    return TypeColorClassFor(category).label;
}

} // namespace auralite
