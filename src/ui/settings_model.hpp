#pragma once
//
// Settings dialog model (P6-T07).
//
// Seven tabs - general, thresholds (A-14), exclusions, logging, appearance,
// notifications, scheduler - described as data, so the dialog is a generic form
// renderer and everything worth testing lives here instead of in a window
// procedure:
//
//   * a value typed by the user round-trips through AppConfig and back exactly
//     (accept 1);
//   * an invalid value is refused with a string-table key, and the configuration
//     is not modified by a rejected apply (accept 2);
//   * every tab's labels are measured, so a 2x expansion widens the dialog
//     instead of clipping a label (accept 3).
//
// The exclusion editor delegates pattern semantics to the engine that will
// actually use them (ExclusionEngine::NormalisePattern / SetRules), because a
// pattern the dialog accepts and the planner rejects is exactly the bug class
// this editor exists to prevent.
//
#include "core/config.hpp"
#include "core/exclusions.hpp"
#include "core/result.hpp"
#include "core/types.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace auralite {

enum class SettingsTab : std::uint8_t {
    General = 0,
    Thresholds,
    Exclusions,
    Logging,
    Appearance,
    Notifications,
    Scheduler,
};

constexpr std::size_t kSettingsTabCount = 7;

enum class SettingsFieldKind : std::uint8_t {
    Bool = 0,
    Integer,
    Real,
    Choice,
    ReadOnly,
    ExclusionList,
};

struct SettingsField {
    std::string id;      // stable, dotted: "appearance.mapCols"
    SettingsTab tab{SettingsTab::General};
    SettingsFieldKind kind{SettingsFieldKind::Integer};
    std::string label;   // English label shown next to the control
    std::string value;   // current text value
    std::string unit;    // "%", "MiB", "KiB", "days", "" - rendered after the edit box
    double minValue{0.0};
    double maxValue{0.0};
    bool bounded{false};
    std::vector<std::string> choices;
    std::string errorKey; // IDS_* key when this field failed validation
};

// String keys the dialog shows for refused input. Kept in this module so the
// window cannot invent its own wording.
namespace settings_keys {
inline constexpr const char* kErrNumber = "IDS_SETTINGS_ERR_NUMBER";
inline constexpr const char* kErrRange = "IDS_SETTINGS_ERR_RANGE";
inline constexpr const char* kErrChoice = "IDS_SETTINGS_ERR_CHOICE";
inline constexpr const char* kErrPatternRequired = "IDS_SETTINGS_ERR_PATTERN_REQUIRED";
inline constexpr const char* kErrPatternInvalid = "IDS_SETTINGS_ERR_PATTERN_INVALID";
inline constexpr const char* kErrSizeRange = "IDS_SETTINGS_ERR_SIZE_RANGE";
} // namespace settings_keys

// Ranges below are the ones ParseConfigJson (src/core/config.cpp) accepts. Offering a
// range the loader refuses is the "config schema drift" risk P6-T07 names, and the
// round-trip test saves and reloads through that loader to keep the two honest.
//
// Layout of one tab: the label column is sized from the longest label times the
// expansion factor; the field column is fixed so numbers stay aligned.
constexpr int kSettingsDialogMinWidthPx = 600;
constexpr int kSettingsFieldColumnPx = 140;

struct SettingsLayout {
    int labelColumn{0};
    int fieldColumn{kSettingsFieldColumnPx};
    int totalWidth{0};
};

class SettingsModel {
public:
    SettingsModel() { ResetTo(AppConfig{}); }

    static SettingsModel FromConfig(const AppConfig& config) {
        SettingsModel model;
        model.ResetTo(config);
        return model;
    }

    const std::vector<SettingsField>& Fields() const noexcept { return fields_; }
    std::vector<SettingsField>& Fields() noexcept { return fields_; }

    const SettingsField* Find(std::string_view id) const {
        for (const auto& f : fields_) {
            if (f.id == id) return &f;
        }
        return nullptr;
    }

    // Mirrors what the dialog does when the user types: the value is stored as
    // text and only interpreted on apply.
    bool SetValue(std::string_view id, std::string value) {
        for (auto& f : fields_) {
            if (f.id == id) {
                f.value = std::move(value);
                f.errorKey.clear();
                return true;
            }
        }
        return false;
    }

    std::string Value(std::string_view id) const {
        const SettingsField* f = Find(id);
        return f ? f->value : std::string{};
    }

    std::vector<const SettingsField*> FieldsOnTab(SettingsTab tab) const {
        std::vector<const SettingsField*> out;
        for (const auto& f : fields_) {
            if (f.tab == tab) out.push_back(&f);
        }
        return out;
    }

    // Validates every field in place and collects the errors. Returns true when the
    // whole dialog may be applied.
    bool Validate() {
        errors_.clear();
        for (auto& f : fields_) {
            f.errorKey.clear();
            if (f.kind == SettingsFieldKind::ReadOnly || f.kind == SettingsFieldKind::Bool ||
                f.kind == SettingsFieldKind::ExclusionList) {
                continue;
            }
            const std::string key = ValidateField(f);
            if (!key.empty()) {
                f.errorKey = key;
                errors_.push_back(f.id + ": " + key);
            }
        }
        for (const std::string& e : ExclusionErrors()) errors_.push_back("exclusions: " + e);
        return errors_.empty();
    }

    const std::vector<std::string>& Errors() const noexcept { return errors_; }

    // Applies the current values on top of the configuration the dialog was opened
    // with. When validation fails, `ok` is false and the returned config is the
    // untouched original - a rejected dialog must not half-apply.
    AppConfig ToConfig(bool* ok = nullptr) const {
        if (!ValidateFields()) {
            if (ok) *ok = false;
            return base_;
        }
        AppConfig cfg = base_;
        cfg.theme = Value("appearance.theme") == "Dark" ? ThemeMode::Dark : ThemeMode::Light;
        cfg.fullDefragThresholdPct = ParseRealValue("thresholds.fullDefragPct", cfg.fullDefragThresholdPct);
        cfg.largeFileThresholdBytes = ParseSizeMiB("general.largeFileThresholdMiB", cfg.largeFileThresholdBytes);
        cfg.quickDefragMinFragments =
            static_cast<std::uint32_t>(ParseUIntValue("general.quickMinFragments", cfg.quickDefragMinFragments));
        cfg.quickDefragMinSizeBytes = ParseSizeKiB("general.quickMinSizeKiB", cfg.quickDefragMinSizeBytes);
        cfg.mapCols = static_cast<std::uint32_t>(ParseUIntValue("appearance.mapCols", cfg.mapCols));
        cfg.mapRows = static_cast<std::uint32_t>(ParseUIntValue("appearance.mapRows", cfg.mapRows));
        cfg.logRetentionDays =
            static_cast<std::uint32_t>(ParseUIntValue("logging.retentionDays", cfg.logRetentionDays));
        cfg.maxHistoryOperations =
            static_cast<std::uint32_t>(ParseUIntValue("logging.maxHistoryOperations", cfg.maxHistoryOperations));
        cfg.logMaxFileBytes = ParseSizeMiB("logging.maxFileMiB", cfg.logMaxFileBytes);
        cfg.logMaxRotations =
            static_cast<std::uint32_t>(ParseUIntValue("logging.maxRotations", cfg.logMaxRotations));
        cfg.verboseLogPaths = Value("logging.verbosePaths") == "true";
        cfg.verifyChecksumsSample = Value("general.verifySample") == "true";
        cfg.notifyOnComplete = Value("notifications.onComplete") == "true";
        cfg.minimizeToTray = Value("notifications.minimizeToTray") == "true";
        cfg.quietHoursStartHour =
            static_cast<std::uint32_t>(ParseUIntValue("notifications.quietStart", cfg.quietHoursStartHour));
        cfg.quietHoursEndHour =
            static_cast<std::uint32_t>(ParseUIntValue("notifications.quietEnd", cfg.quietHoursEndHour));
        cfg.exclusions = exclusions_;
        if (ok) *ok = true;
        return cfg;
    }

    // ---- exclusion editor ----------------------------------------------------

    const std::vector<ExclusionRule>& Exclusions() const noexcept { return exclusions_; }

    // Returns "" when the rule is acceptable, otherwise the string key to show.
    static std::string ValidateExclusionRule(const ExclusionRule& rule) {
        if (rule.kind != ExclusionKind::SizeRange && rule.pattern.empty() &&
            rule.kind != ExclusionKind::Category) {
            return settings_keys::kErrPatternRequired;
        }
        if (rule.kind == ExclusionKind::SizeRange && rule.maxSizeBytes == 0 && rule.minSizeBytes == 0) {
            return settings_keys::kErrPatternRequired;
        }
        if (rule.maxSizeBytes != 0 && rule.maxSizeBytes < rule.minSizeBytes) {
            return settings_keys::kErrSizeRange;
        }
        // The engine is the authority on pattern semantics: if it refuses the rule,
        // the dialog refuses it too, with the same wording it would use at load time.
        ExclusionEngine engine;
        const Result<void> res = engine.SetRules({rule});
        if (!res) return settings_keys::kErrPatternInvalid;
        return std::string{};
    }

    bool AddExclusion(ExclusionRule rule) {
        const std::string key = ValidateExclusionRule(rule);
        exclusionErrors_.clear();
        if (!key.empty()) {
            exclusionErrors_.push_back(key);
            return false;
        }
        rule.pattern = ExclusionEngine::NormalisePattern(rule.pattern, nullptr);
        exclusions_.push_back(std::move(rule));
        return true;
    }

    bool RemoveExclusion(std::size_t index) {
        if (index >= exclusions_.size()) return false;
        exclusions_.erase(exclusions_.begin() + static_cast<std::ptrdiff_t>(index));
        return true;
    }

    bool SetExclusionEnabled(std::size_t index, bool enabled) {
        if (index >= exclusions_.size()) return false;
        exclusions_[index].enabled = enabled;
        return true;
    }

    const std::vector<std::string>& ExclusionErrors() const noexcept { return exclusionErrors_; }
    void ClearExclusionErrors() { exclusionErrors_.clear(); }

    // ---- layout --------------------------------------------------------------

    // Widest label on a tab, expanded; the dialog takes the maximum across tabs so
    // switching tabs does not resize the window.
    SettingsLayout Layout(double expandFactor = 1.0) const {
        const double expand = expandFactor > 0.0 ? expandFactor : 1.0;
        SettingsLayout layout{};
        int widest = 0;
        for (const auto& f : fields_) {
            widest = std::max(widest, static_cast<int>(MeasureTextPx(f.label) * expand + 0.5));
        }
        layout.labelColumn = widest;
        layout.totalWidth = layout.labelColumn + layout.fieldColumn + 90; // + unit and padding
        return layout;
    }

    // Same proportional-font estimate as the file-detail layout, so "fits" means
    // the same thing in both dialogs and in the tests.
    static int MeasureTextPx(std::string_view text, int emPx = 13) {
        double width = 0.0;
        for (char c : text) {
            width += (c >= '0' && c <= '9') ? 0.62 * static_cast<double>(emPx) : 0.55 * static_cast<double>(emPx);
        }
        return static_cast<int>(width + 0.5);
    }

    // Rebuilds every field from a configuration, keeping the field list identity
    // (ids, tabs, ranges) so a reload after apply does not reshuffle the dialog.
    void ResetTo(const AppConfig& config) {
        base_ = config;
        exclusions_ = config.exclusions;
        exclusionErrors_.clear();
        errors_.clear();
        const AppConfig& c = config;
        const auto MakeField = [](std::string id, SettingsTab tab, SettingsFieldKind kind,
                                  std::string label, std::string value, std::string unit,
                                  double minValue, double maxValue, bool bounded,
                                  std::vector<std::string> choices) {
            SettingsField field{};
            field.id = std::move(id);
            field.tab = tab;
            field.kind = kind;
            field.label = std::move(label);
            field.value = std::move(value);
            field.unit = std::move(unit);
            field.minValue = minValue;
            field.maxValue = maxValue;
            field.bounded = bounded;
            field.choices = std::move(choices);
            return field;
        };
        fields_ = {
            MakeField("general.verifySample", SettingsTab::General, SettingsFieldKind::Bool,
             "Verify checksums on a sample of moved files", BoolText(c.verifyChecksumsSample), "", 0, 0, false, {}),
            MakeField("general.largeFileThresholdMiB", SettingsTab::General, SettingsFieldKind::Integer,
             "Large-file threshold", std::to_string(c.largeFileThresholdBytes / (1024ull * 1024ull)), "MiB",
             1, 1048576.0, true, {}),
            MakeField("general.quickMinFragments", SettingsTab::General, SettingsFieldKind::Integer,
             "Quick defrag: minimum fragments", std::to_string(c.quickDefragMinFragments), "", 2, 10000, true, {}),
            MakeField("general.quickMinSizeKiB", SettingsTab::General, SettingsFieldKind::Integer,
             "Quick defrag: minimum file size", std::to_string(c.quickDefragMinSizeBytes / 1024ull), "KiB",
             1, 4294967296.0, true, {}),

            MakeField("thresholds.fullDefragPct", SettingsTab::Thresholds, SettingsFieldKind::Real,
             "Full defrag from (free space)", RealText(c.fullDefragThresholdPct), "%", 5.0, 15.0, true, {}),
            MakeField("thresholds.analysisOnlyPct", SettingsTab::Thresholds, SettingsFieldKind::ReadOnly,
             "Analysis only below (fixed safety floor)", RealText(c.minFreeSpaceAnalysisOnlyPct), "%", 0, 0, false, {}),

            MakeField("exclusions.list", SettingsTab::Exclusions, SettingsFieldKind::ExclusionList,
             "Rules (path, wildcard, extension or size range)", std::string{}, "", 0, 0, false, {}),

            MakeField("logging.retentionDays", SettingsTab::Logging, SettingsFieldKind::Integer,
             "Keep history for", std::to_string(c.logRetentionDays), "days", 1, 3650, true, {}),
            MakeField("logging.maxHistoryOperations", SettingsTab::Logging, SettingsFieldKind::Integer,
             "Keep at most operations", std::to_string(c.maxHistoryOperations), "", 10, 50000, true, {}),
            MakeField("logging.maxFileMiB", SettingsTab::Logging, SettingsFieldKind::Integer,
             "Rotate the log at", std::to_string(c.logMaxFileBytes / (1024ull * 1024ull)), "MiB",
             1, 100.0, true, {}),
            MakeField("logging.maxRotations", SettingsTab::Logging, SettingsFieldKind::Integer,
             "Keep rotated log files", std::to_string(c.logMaxRotations), "", 1, 50, true, {}),
            MakeField("logging.verbosePaths", SettingsTab::Logging, SettingsFieldKind::Bool,
             "Write full paths to the log", BoolText(c.verboseLogPaths), "", 0, 0, false, {}),

            MakeField("appearance.theme", SettingsTab::Appearance, SettingsFieldKind::Choice,
             "Theme", c.theme == ThemeMode::Dark ? "Dark" : "Light", "", 0, 0, false, {"Light", "Dark"}),
            MakeField("appearance.mapCols", SettingsTab::Appearance, SettingsFieldKind::Integer,
             "Drive map columns", std::to_string(c.mapCols), "", 20, 400, true, {}),
            MakeField("appearance.mapRows", SettingsTab::Appearance, SettingsFieldKind::Integer,
             "Drive map rows", std::to_string(c.mapRows), "", 10, 200, true, {}),

            MakeField("notifications.onComplete", SettingsTab::Notifications, SettingsFieldKind::Bool,
             "Notify when an operation completes", BoolText(c.notifyOnComplete), "", 0, 0, false, {}),
            MakeField("notifications.minimizeToTray", SettingsTab::Notifications, SettingsFieldKind::Bool,
             "Minimise to the notification area", BoolText(c.minimizeToTray), "", 0, 0, false, {}),
            MakeField("notifications.quietStart", SettingsTab::Notifications, SettingsFieldKind::Integer,
             "Quiet hours start", std::to_string(c.quietHoursStartHour), "hour", 0, 23, true, {}),
            MakeField("notifications.quietEnd", SettingsTab::Notifications, SettingsFieldKind::Integer,
             "Quiet hours end", std::to_string(c.quietHoursEndHour), "hour", 0, 23, true, {}),

            MakeField("scheduler.status", SettingsTab::Scheduler, SettingsFieldKind::ReadOnly,
             "Scheduled task", "Managed with the command line (scheduler install)", "", 0, 0, false, {}),
            MakeField("scheduler.note", SettingsTab::Scheduler, SettingsFieldKind::ReadOnly,
             "Note", "Scheduled runs never store credentials and never run on solid-state media", "",
             0, 0, false, {}),
        };
    }

private:
    static std::string BoolText(bool v) { return v ? "true" : "false"; }

    static std::string RealText(double v) {
        // One decimal is what every A-14 threshold is expressed in; more digits would
        // make the round-trip comparison depend on float formatting.
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%.1f", v);
        return std::string(buf);
    }

    static bool ParseUInt(std::string_view text, std::uint64_t* out) {
        if (text.empty()) return false;
        std::uint64_t value = 0;
        for (char c : text) {
            if (c < '0' || c > '9') return false;
            const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
            if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return false;
            value = value * 10 + digit;
        }
        *out = value;
        return true;
    }

    static bool ParseReal(std::string_view text, double* out) {
        if (text.empty()) return false;
        std::string copy(text);
        std::size_t used = 0;
        try {
            const double value = std::stod(copy, &used);
            if (used != copy.size() || !std::isfinite(value)) return false;
            *out = value;
            return true;
        } catch (...) {
            return false;
        }
    }

    std::string ValidateField(const SettingsField& f) const {
        switch (f.kind) {
            case SettingsFieldKind::Integer: {
                std::uint64_t v = 0;
                if (!ParseUInt(f.value, &v)) return settings_keys::kErrNumber;
                if (f.bounded) {
                    if (v < static_cast<std::uint64_t>(f.minValue) ||
                        v > static_cast<std::uint64_t>(f.maxValue)) {
                        return settings_keys::kErrRange;
                    }
                }
                return {};
            }
            case SettingsFieldKind::Real: {
                double v = 0.0;
                if (!ParseReal(f.value, &v)) return settings_keys::kErrNumber;
                if (f.bounded && (v < f.minValue || v > f.maxValue)) return settings_keys::kErrRange;
                return {};
            }
            case SettingsFieldKind::Choice: {
                if (std::find(f.choices.begin(), f.choices.end(), f.value) == f.choices.end()) {
                    return settings_keys::kErrChoice;
                }
                return {};
            }
            case SettingsFieldKind::Bool:
            case SettingsFieldKind::ReadOnly:
            case SettingsFieldKind::ExclusionList:
                return {};
        }
        return {};
    }

    bool ValidateFields() const {
        for (const auto& f : fields_) {
            if (!ValidateField(f).empty()) return false;
        }
        for (const auto& rule : exclusions_) {
            if (!ValidateExclusionRule(rule).empty()) return false;
        }
        return true;
    }

    double ParseRealValue(std::string_view id, double fallback) const {
        const SettingsField* f = Find(id);
        double v = 0.0;
        return (f && ParseReal(f->value, &v)) ? v : fallback;
    }

    std::uint64_t ParseUIntValue(std::string_view id, std::uint64_t fallback) const {
        const SettingsField* f = Find(id);
        std::uint64_t v = 0;
        return (f && ParseUInt(f->value, &v)) ? v : fallback;
    }

    std::uint64_t ParseSizeMiB(std::string_view id, std::uint64_t fallbackBytes) const {
        const SettingsField* f = Find(id);
        std::uint64_t v = 0;
        return (f && ParseUInt(f->value, &v)) ? v * 1024ull * 1024ull : fallbackBytes;
    }

    std::uint64_t ParseSizeKiB(std::string_view id, std::uint64_t fallbackBytes) const {
        const SettingsField* f = Find(id);
        std::uint64_t v = 0;
        return (f && ParseUInt(f->value, &v)) ? v * 1024ull : fallbackBytes;
    }

    std::vector<SettingsField> fields_;
    std::vector<ExclusionRule> exclusions_;
    std::vector<std::string> errors_;
    std::vector<std::string> exclusionErrors_;
    AppConfig base_{};
};

} // namespace auralite
