#pragma once
//
// Accessibility model (P6-T11, R-076/R-086).
//
// Four acceptance criteria, and the interesting thing about them is that three are claims
// about *absence* of a gap between what exists and what a screen reader can reach:
//
//   1. "UIA exposes 100% of actionable controls" - so the actionable controls are enumerated
//      as data, and the audit fails if any of them is custom-drawn with no standard control
//      carrying it, has no name that resolves, or has no keyboard route at all;
//   2. "Narrator can complete Analyze -> Stop" - so the route is a sequence of key bindings
//      driving the same `UiStateMachine` the menus drive, and the test walks it without a
//      mouse;
//   3. "0 clipped labels at 96/144/192 DPI" - so every dialog's label column is measured at
//      each scale against the text that has to fit in it;
//   4. "contrast >= 4.5:1" - the palette does not depend on DPI, which is exactly why this
//      criterion can be asserted at all three scales from the P6-T09 surface registry.
//
// The map is the hard case and the plan names it ([VERIFY] V-28): a D2D-drawn grid has no
// UIA tree, so the answer is not a hand-written provider but a standard control that carries
// the same information - `BuildMapAccessibleTable` produces the rows for a read-only list
// view, which UIA already exposes as a table.
//
#include "reporting/cluster_aggregator.hpp"
#include "ui/action_state.hpp"
#include "ui/shell_layout.hpp"
#include "ui/settings_model.hpp"
#include "ui/theme_tokens.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace auralite {

// ---- the controls ---------------------------------------------------------

enum class ElementKind : std::uint8_t {
    List = 0,      // list view: UIA DataGrid/List
    Table,         // report list view: UIA Table
    TabGroup,
    Button,
    TextField,
    CheckBox,
    ComboBox,
    StatusText,
    Menu,
    CustomGraphic  // drawn by us: must name a standard control that carries it
};

inline const char* ElementKindName(ElementKind kind) noexcept {
    switch (kind) {
        case ElementKind::List: return "list";
        case ElementKind::Table: return "table";
        case ElementKind::TabGroup: return "tabs";
        case ElementKind::Button: return "button";
        case ElementKind::TextField: return "text-field";
        case ElementKind::CheckBox: return "check-box";
        case ElementKind::ComboBox: return "combo-box";
        case ElementKind::StatusText: return "status";
        case ElementKind::Menu: return "menu";
        case ElementKind::CustomGraphic: return "custom-graphic";
    }
    return "unknown";
}

// Kinds that Windows exposes to UI Automation on its own. A CustomGraphic is not one of them,
// which is why the audit demands a fallback for it.
inline bool IsStandardKind(ElementKind kind) noexcept { return kind != ElementKind::CustomGraphic; }

struct AccessibleElement {
    const char* automationId;  // stable, dotted, unique
    ElementKind kind;
    const char* nameKey;       // IDS_* the screen reader announces
    const char* helpKey;       // IDS_* or "" - optional description
    const char* accelerator;   // "Ctrl+A" when the element has a direct key, "" otherwise
    bool actionable;           // participates in an operation the user can start or stop
    int tabOrder;              // >= 0 when reachable by Tab, -1 otherwise
    const char* fallbackId;    // CustomGraphic only: the standard control carrying it
};

inline const std::vector<AccessibleElement>& AccessibleElements() {
    static const std::vector<AccessibleElement> elements = {
        // main window (P6-T01 / P6-T02 / P6-T04)
        {"drive.list", ElementKind::List, "IDS_A11Y_DRIVE_LIST", "", "", true, 0, ""},
        {"main.tabs", ElementKind::TabGroup, "IDS_A11Y_VIEWS", "", "", false, 1, ""},
        {"file.list", ElementKind::List, "IDS_TAB_FILE_LIST", "", "", false, 2, ""},
        {"map.pane", ElementKind::CustomGraphic, "IDS_TAB_DRIVE_MAP", "IDS_A11Y_MAP_HELP", "Ctrl+T", false, 3,
         "map.table"},
        {"map.table", ElementKind::Table, "IDS_A11Y_MAP_TABLE", "IDS_A11Y_MAP_HELP", "Ctrl+T", false, 4, ""},
        {"status.bar", ElementKind::StatusText, "IDS_A11Y_STATUS", "", "", false, -1, ""},
        // actions: the same four the menu and the tray expose
        {"action.analyze", ElementKind::Menu, "IDS_TRAY_ANALYZE", "", "Ctrl+A", true, -1, ""},
        {"action.defrag", ElementKind::Menu, "IDS_TRAY_DEFRAG", "", "Ctrl+D", true, -1, ""},
        {"action.pause", ElementKind::Menu, "IDS_TRAY_PAUSE", "", "Ctrl+P", true, -1, ""},
        {"action.stop", ElementKind::Menu, "IDS_TRAY_STOP", "", "Ctrl+S", true, -1, ""},
        {"action.settings", ElementKind::Menu, "IDS_TRAY_SETTINGS", "", "Ctrl+,", true, -1, ""},
        {"action.history", ElementKind::Menu, "IDS_TRAY_HISTORY", "", "Ctrl+H", true, -1, ""},
        // P6-T12: the scenario picker. It is a menu item rather than a dialog control because
        // that is how it is reached - and it is in this registry for the same reason every
        // other action is: an entry a keyboard user cannot find is an entry that does not exist.
        {"action.demo", ElementKind::Menu, "IDS_DEMO_MENU_OPEN", "", "Ctrl+Shift+D", true, -1, ""},
        {"tray.icon", ElementKind::Menu, "IDS_APP_TITLE", "", "Win+B", true, -1, ""},
        // settings dialog (P6-T07)
        {"settings.tabs", ElementKind::TabGroup, "IDS_A11Y_SETTINGS", "", "", false, 10, ""},
        {"settings.fields", ElementKind::TextField, "IDS_A11Y_SETTINGS", "", "", false, 11, ""},
        {"settings.exclusions", ElementKind::List, "IDS_A11Y_EXCLUSIONS", "", "", false, 12, ""},
        {"settings.ok", ElementKind::Button, "IDS_A11Y_OK", "", "", false, 13, ""},
        {"settings.cancel", ElementKind::Button, "IDS_A11Y_CANCEL", "", "", false, 14, ""},
        // history dialog (P6-T08)
        {"history.search", ElementKind::TextField, "IDS_HISTORY_SEARCH_HINT", "", "", false, 20, ""},
        {"history.errorsOnly", ElementKind::CheckBox, "IDS_HISTORY_ERRORS_ONLY", "", "", false, 21, ""},
        {"history.list", ElementKind::List, "IDS_HISTORY_TITLE", "", "", false, 22, ""},
        {"history.export", ElementKind::Button, "IDS_HISTORY_EXPORT", "", "", true, 23, ""},
        {"history.clear", ElementKind::Button, "IDS_HISTORY_CLEAR", "", "", true, 24, ""},
        {"history.close", ElementKind::Button, "IDS_HISTORY_CLOSE", "", "", false, 25, ""},
        // file detail dialog (P6-T05)
        {"detail.list", ElementKind::List, "IDS_A11Y_DETAIL", "", "", false, 30, ""},
        {"detail.close", ElementKind::Button, "IDS_A11Y_CLOSE", "", "", false, 31, ""},
    };
    return elements;
}

// ---- key bindings ---------------------------------------------------------

// One table decides which key does what, so the menu accelerator text, the accelerator
// table the window builds and the journey test all come from the same rows.
struct KeyBinding {
    const char* keys;       // "Ctrl+A"
    unsigned vk;            // virtual-key code
    bool ctrl;
    bool shift;
    bool alt;
    const char* elementId;  // the control the key acts on
    const char* menuCommand; // IDM_* name (resolved by the window), "" for view keys
};

inline const std::vector<KeyBinding>& KeyBindings() {
    static const std::vector<KeyBinding> bindings = {
        {"Ctrl+A", 'A', true, false, false, "action.analyze", "IDM_ACTION_ANALYZE"},
        {"Ctrl+D", 'D', true, false, false, "action.defrag", "IDM_ACTION_DEFRAG"},
        {"Ctrl+P", 'P', true, false, false, "action.pause", "IDM_ACTION_PAUSE"},
        {"Ctrl+S", 'S', true, false, false, "action.stop", "IDM_ACTION_STOP"},
        {"Ctrl+H", 'H', true, false, false, "action.history", "IDM_TOOLS_HISTORY"},
        {"Ctrl+T", 'T', true, false, false, "map.table", "IDM_VIEW_MAP_TABLE"},
        {"Ctrl+,", 0xBC, true, false, false, "action.settings", "IDM_TOOLS_SETTINGS"}, // VK_OEM_COMMA
        {"Ctrl+Shift+D", 'D', true, true, false, "action.demo", "IDM_TOOLS_DEMO_SCENARIO"},
        {"F6", 0x75, false, false, false, "main.tabs", ""}, // VK_F6, spelled out so this header stays Win32-free
        // The tray icon is reached with Win+B, which belongs to the shell and cannot be
        // registered as an accelerator. It is listed so the audit knows the route exists
        // and does not report the one control we cannot put in the Tab ring.
        {"Win+B", 0x42, false, false, true, "tray.icon", ""},
    };
    return bindings;
}

inline const KeyBinding* FindBindingByKeys(std::string_view keys) {
    for (const auto& binding : KeyBindings()) {
        if (keys == binding.keys) return &binding;
    }
    return nullptr;
}

inline const AccessibleElement* FindElement(std::string_view automationId) {
    for (const auto& element : AccessibleElements()) {
        if (automationId == element.automationId) return &element;
    }
    return nullptr;
}

// ---- audit ----------------------------------------------------------------

struct AccessibilityViolation {
    std::string elementId;
    std::string problem;
};

// Accept 1: 100% of actionable controls exposed. The rules are the ones that actually keep a
// control out of reach: no name, no keyboard route, a custom-drawn control nobody carries,
// two elements claiming the same Tab stop or the same id.
inline std::vector<AccessibilityViolation> AuditAccessibility() {
    std::vector<AccessibilityViolation> violations;
    std::vector<std::string> ids;
    std::vector<int> tabStops;

    for (const auto& element : AccessibleElements()) {
        const std::string id{element.automationId};
        if (std::find(ids.begin(), ids.end(), id) != ids.end()) {
            violations.push_back({id, "duplicate automation id"});
        }
        ids.push_back(id);

        if (element.nameKey == nullptr || StringTable::Lookup(element.nameKey).empty()) {
            violations.push_back({id, "no accessible name (key does not resolve)"});
        }
        if (element.helpKey != nullptr && *element.helpKey != '\0' &&
            StringTable::Lookup(element.helpKey).empty()) {
            violations.push_back({id, "help text key does not resolve"});
        }
        if (element.kind == ElementKind::CustomGraphic) {
            if (element.actionable) {
                violations.push_back({id, "custom-drawn control marked actionable: UIA cannot invoke it"});
            }
            const AccessibleElement* fallback =
                element.fallbackId != nullptr ? FindElement(element.fallbackId) : nullptr;
            if (fallback == nullptr) {
                violations.push_back({id, "custom-drawn control without a fallback"});
            } else if (!IsStandardKind(fallback->kind)) {
                violations.push_back({id, "fallback is not a standard control"});
            }
        }
        if (element.tabOrder >= 0) {
            if (std::find(tabStops.begin(), tabStops.end(), element.tabOrder) != tabStops.end()) {
                violations.push_back({id, "duplicate Tab stop"});
            }
            tabStops.push_back(element.tabOrder);
        }
        if (element.actionable) {
            const bool hasAccelerator = element.accelerator != nullptr && *element.accelerator != '\0';
            const bool inTabOrder = element.tabOrder >= 0;
            if (!hasAccelerator && !inTabOrder) {
                violations.push_back({id, "actionable with neither an accelerator nor a Tab stop"});
            }
            // An accelerator that no binding implements is a label, not a route.
            if (hasAccelerator && FindBindingByKeys(element.accelerator) == nullptr) {
                violations.push_back({id, "accelerator is not in the key map"});
            }
        }
    }

    // Every binding must point at a real element, and no two bindings may share a key.
    std::vector<std::string> keys;
    for (const auto& binding : KeyBindings()) {
        const std::string keyText{binding.keys};
        if (std::find(keys.begin(), keys.end(), keyText) != keys.end()) {
            violations.push_back({binding.elementId, "duplicate key binding: " + keyText});
        }
        keys.push_back(keyText);
        if (FindElement(binding.elementId) == nullptr) {
            violations.push_back({binding.elementId, "binding points at an unknown element"});
        }
    }
    return violations;
}

// ---- the keyboard journey (accept 2) --------------------------------------

struct JourneyStep {
    const char* focusElementId;  // what has focus when the key is pressed
    const char* keys;            // "" = a pure focus step
    const char* targetElementId; // the control the key acts on
    UiEvent event;               // what the application does as a result
    bool sendsEvent;             // false for pure focus/view steps
};

struct JourneyStepResult {
    bool ok{false};
    std::string note;
    UiState state{UiState::Idle};
};

struct KeyboardJourney {
    std::vector<JourneyStepResult> steps;
    bool completed{false};
    UiState finalState{UiState::Idle};
};

// Analyze -> Stop with nothing but the keyboard, driven through the same state machine the
// menus use. `media` and `elevated` are the guards a real volume would supply.
inline KeyboardJourney RunAnalyzeStopJourney(MediaClass media, bool elevated) {
    static const std::vector<JourneyStep> kSteps = {
        // Tab reaches the drive list; the two accelerators are window-wide, so focus stays
        // where the user put it - which is how a keyboard user actually drives the window.
        {"drive.list", "", "drive.list", UiEvent::Analyze, false},
        {"drive.list", "Ctrl+A", "action.analyze", UiEvent::Analyze, true},
        {"drive.list", "Ctrl+S", "action.stop", UiEvent::Stop, true},
    };
    UiGuards guards{};
    guards.media = media;
    guards.elevated = elevated;
    guards.preflightPassed = true;

    KeyboardJourney journey{};
    UiState state = UiState::Idle;
    for (const auto& step : kSteps) {
        JourneyStepResult result{};
        if (FindElement(step.focusElementId) == nullptr || FindElement(step.targetElementId) == nullptr) {
            result.note = std::string("no such element: ") + step.focusElementId;
            journey.steps.push_back(result);
            journey.finalState = state;
            return journey;
        }
        if (*step.keys != '\0') {
            const KeyBinding* binding = FindBindingByKeys(step.keys);
            if (binding == nullptr) {
                result.note = std::string("no key binding for ") + step.keys;
                journey.steps.push_back(result);
                journey.finalState = state;
                return journey;
            }
            // The key must act on the control the journey expects, otherwise the user is
            // pressing a key that does something else.
            if (std::string(binding->elementId) != step.targetElementId) {
                result.note = std::string(step.keys) + " acts on " + binding->elementId;
                journey.steps.push_back(result);
                journey.finalState = state;
                return journey;
            }
        }
        if (step.sendsEvent) {
            const UiTransition transition = UiStateMachine::OnEvent(state, step.event, guards);
            if (!transition.allowed) {
                result.note = std::string("transition refused from state ") +
                              std::to_string(static_cast<int>(state));
                journey.steps.push_back(result);
                journey.finalState = state;
                return journey;
            }
            state = transition.to;
        }
        result.ok = true;
        result.state = state;
        journey.steps.push_back(result);
    }
    journey.finalState = state;
    journey.completed = state == UiState::Idle;
    return journey;
}

// ---- the map as a table (accept 1, the hard case) -------------------------

inline const char* ClusterCategoryNameKey(ClusterCategory category) noexcept {
    switch (category) {
        case ClusterCategory::Free: return "IDS_A11Y_CAT_FREE";
        case ClusterCategory::UsedContiguous: return "IDS_A11Y_CAT_USED";
        case ClusterCategory::Fragmented: return "IDS_A11Y_CAT_FRAG";
        case ClusterCategory::UnmovableSystem: return "IDS_A11Y_CAT_UNMOVABLE";
        case ClusterCategory::MftZone: return "IDS_A11Y_CAT_MFTZONE";
        case ClusterCategory::Mft: return "IDS_A11Y_CAT_MFT";
        case ClusterCategory::Excluded: return "IDS_A11Y_CAT_EXCLUDED";
        case ClusterCategory::SelectedFile: return "IDS_A11Y_CAT_SELECTED";
        case ClusterCategory::BeingProcessed: return "IDS_A11Y_CAT_PROCESSING";
    }
    return "IDS_A11Y_CAT_FREE";
}

struct MapTableRow {
    ClusterCount first{0};
    ClusterCount count{0};
    ClusterCategory category{ClusterCategory::Free};
    std::string fileName;  // empty unless the run belongs to one dominant file
};

struct MapAccessibleTable {
    std::vector<MapTableRow> rows;
    ClusterCount coveredClusters{0};
    ClusterCount omittedClusters{0};
    std::size_t omittedRows{0};
    ClusterCount totalClusters{0};

    bool Complete() const noexcept { return omittedClusters == 0 && omittedRows == 0; }

    // Screen-reader text for one row: the cluster range and the category, plus the file when
    // one dominates. Never a path - only a name - so the table cannot leak more than the map.
    std::string RowText(std::size_t index) const {
        if (index >= rows.size()) return {};
        const MapTableRow& row = rows[index];
        const std::string range =
            StringTable::Format("IDS_A11Y_MAP_REGION",
                                {std::to_string(row.first), std::to_string(row.first + row.count - 1)});
        const std::string category{StringTable::Lookup(ClusterCategoryNameKey(row.category))};
        if (row.fileName.empty()) {
            return StringTable::Format("IDS_A11Y_ROW", {range, category});
        }
        return StringTable::Format("IDS_A11Y_ROW_FILE", {range, category, row.fileName});
    }

    // The trailing row that says how much was left out, so a truncated table never pretends
    // to be the whole volume.
    std::string OmittedText() const {
        if (Complete()) return {};
        return StringTable::Format("IDS_A11Y_MAP_MORE",
                                   {std::to_string(omittedRows), std::to_string(omittedClusters)});
    }
};

// The file that dominates one cell, if the grid recorded one.
inline std::string CellDominantFileName(const ClusterGrid& grid, const ClusterCell& cell) {
    if (cell.hitInfo < grid.hitFiles.size()) return grid.hitFiles[cell.hitInfo].name;
    if (cell.dominantFileId != kInvalidFileId) {
        for (const auto& file : grid.hitFiles) {
            if (file.id == cell.dominantFileId) return file.name;
        }
    }
    return {};
}

// Consecutive cells with the same category (and the same dominant file) collapse into one
// row, so a mostly-free volume is a handful of rows rather than 20,000. The cap keeps a
// screen reader from having to walk a table the size of the disk; when it bites, the last row
// says exactly how much was left out.
inline MapAccessibleTable BuildMapAccessibleTable(const ClusterGrid& grid, std::size_t maxRows = 500) {
    std::vector<MapTableRow> merged;
    for (const auto& cell : grid.cells) {
        MapTableRow row{};
        row.first = 0;
        row.count = cell.totalClusters;
        row.category = cell.dominant;
        row.fileName = CellDominantFileName(grid, cell);
        if (!merged.empty() && merged.back().category == row.category &&
            merged.back().fileName == row.fileName) {
            merged.back().count += row.count;
            continue;
        }
        merged.push_back(std::move(row));
    }
    // Positions are assigned after merging, so a row's range is the sum of the cells it ate.
    ClusterCount running = 0;
    for (auto& row : merged) {
        row.first = running;
        running += row.count;
    }

    MapAccessibleTable table{};
    table.totalClusters = running;
    if (merged.size() <= maxRows) {
        table.rows = std::move(merged);
    } else {
        table.rows.assign(merged.begin(), merged.begin() + static_cast<std::ptrdiff_t>(maxRows));
        table.omittedRows = merged.size() - maxRows;
        for (std::size_t i = maxRows; i < merged.size(); ++i) table.omittedClusters += merged[i].count;
    }
    for (const auto& row : table.rows) table.coveredClusters += row.count;
    return table;
}

// ---- labels at 96 / 144 / 192 DPI (accept 3) -----------------------------

// The three reference scalings the plan names: 96 dpi = 100%, 144 = 150%, 192 = 200%.
inline const std::vector<int>& ReferenceDpiPercents() {
    static const std::vector<int> percents = {100, 150, 200};
    return percents;
}

// P6-T08's dialog, widened once: its eight columns are 1,080 DIPs and the old 1,040 window
// clipped the last one at every scale. One constant, used by the audit and by the window.
inline constexpr int kHistoryDialogMinWidthDip = 1120;

struct DpiLabelReport {
    int dpiPercent{100};
    std::vector<std::string> problems;
};

// Every dialog we own, measured at one scale: the shell layout from P6-T01, the settings
// dialog's label column from P6-T07, and the history dialog's column arithmetic. Clipping is
// a per-dialog failure, so each one is checked where its geometry lives instead of trusting
// one global number.
inline DpiLabelReport AuditLabelsAt(int dpiPercent) {
    DpiLabelReport report{};
    report.dpiPercent = dpiPercent;

    const ShellContent shell = ShellContent::FromStringTable(100);
    const SizePx minimum = ShellMinimumSize(dpiPercent, shell);
    const ShellLayout layout = LayoutShell(minimum.width, minimum.height, dpiPercent, shell);
    for (const auto& problem : ValidateShellLayout(layout, shell)) {
        report.problems.push_back("shell: " + problem);
    }

    // Settings dialog: the label column must hold the widest label at this scale. The model
    // measures in unscaled pixels, so the comparison scales the em size the way the dialog
    // does when it creates its font.
    const SettingsModel settings = SettingsModel::FromConfig(AppConfig{});
    const int scaledLabelWidth = ScaleDip(settings.Layout(1.0).labelColumn, dpiPercent);
    const int scaledFieldWidth = ScaleDip(settings.Layout(1.0).fieldColumn, dpiPercent);
    if (scaledLabelWidth < ScaleDip(SettingsModel::MeasureTextPx("Minimise to the notification area"), dpiPercent)) {
        report.problems.push_back("settings: label column narrower than its widest label");
    }
    if (ScaleDip(kSettingsDialogMinWidthPx, dpiPercent) < scaledLabelWidth + scaledFieldWidth) {
        report.problems.push_back("settings: dialog minimum narrower than its two columns");
    }

    // History dialog: the eight column widths are fixed DIPs (P6-T08); the dialog minimum has
    // to hold their sum, or the last column is scrolled out of view at every scale.
    //
    // This is a compile-time fact, so it is a static_assert rather than a runtime branch: the
    // branch compared two constants, which is a warning MSVC correctly promotes to an error
    // (C4127), and failing the build is a stronger guarantee than failing a report anyway.
    constexpr int kHistoryColumnsDip = 140 + 60 + 140 + 200 + 70 + 60 + 320 + 90;
    static_assert(kHistoryDialogMinWidthDip >= kHistoryColumnsDip,
                  "the history dialog must be at least as wide as its eight columns");
    return report;
}

} // namespace auralite
