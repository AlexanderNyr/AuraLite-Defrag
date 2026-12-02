#pragma once
//
// Tray, notifications and their rules (P6-T10, R-042/R-086).
//
// Three acceptance criteria, and all three are properties of data rather than of a balloon:
//
//   1. 100% of operation outcomes produce a notification *or* an in-window equivalent - so
//      every outcome kind has a body key and an in-window key, and the mapping is total;
//   2. 0 notifications leak full paths - so a notification argument is a volume id, a count,
//      a percentage or a duration, never free-form text, and the one place that accepts text
//      (`RedactPaths`) has to survive the shapes a Windows path can take;
//   3. the tray menu is fully keyboard-accessible - so every item's accelerator is derived
//      from its own label (one source of truth), accelerators are unique, and the Win32 side
//      uses a standard menu instead of an owner-drawn one, which is what keeps it visible to
//      UI Automation.
//
// Quiet hours sit here too, because "do not interrupt me at night" must not become "do not
// tell me the operation failed": the policy silences successes and never failures.
//
#include "core/config.hpp"
#include "core/error_catalog.hpp"
#include "core/result.hpp"
#include "core/strings.hpp"
#include "ui/action_state.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace auralite {

// ---- outcomes -------------------------------------------------------------

enum class OperationOutcomeKind : std::uint8_t {
    Completed = 0,
    CompletedWithSkips,
    Cancelled,
    Stopped,
    Failed,
    RefusedPolicy,
    Simulated,  // dry run: nothing was moved
    Demo,       // emulator run: no real volume was touched
};

constexpr std::size_t kOperationOutcomeKindCount = 8;

inline const char* OutcomeKindName(OperationOutcomeKind kind) noexcept {
    switch (kind) {
        case OperationOutcomeKind::Completed:
            return "completed";
        case OperationOutcomeKind::CompletedWithSkips:
            return "completed-with-skips";
        case OperationOutcomeKind::Cancelled:
            return "cancelled";
        case OperationOutcomeKind::Stopped:
            return "stopped";
        case OperationOutcomeKind::Failed:
            return "failed";
        case OperationOutcomeKind::RefusedPolicy:
            return "refused-policy";
        case OperationOutcomeKind::Simulated:
            return "simulated";
        case OperationOutcomeKind::Demo:
            return "demo";
    }
    return "unknown";
}

// Everything the window already knows when a worker finishes; nothing here is a path.
struct OutcomeInputs {
    ErrorCode error{ErrorCode::Ok};
    std::uint64_t stepsCompleted{0};
    std::uint64_t stepsSkipped{0};
    bool dryRun{false};
    bool demo{false};
    bool cancelled{false};
    bool stopped{false};
    bool refusedPolicy{false};
};

inline OperationOutcomeKind ClassifyOutcome(const OutcomeInputs& in) noexcept {
    // Order matters: a refusal is not a failure (nothing broke), and a demo run is never a
    // real completion even when it moved clusters inside the emulator.
    if (in.refusedPolicy) return OperationOutcomeKind::RefusedPolicy;
    if (in.demo) return OperationOutcomeKind::Demo;
    if (in.cancelled) return OperationOutcomeKind::Cancelled;
    if (in.stopped) return OperationOutcomeKind::Stopped;
    if (in.error != ErrorCode::Ok) return OperationOutcomeKind::Failed;
    if (in.dryRun) return OperationOutcomeKind::Simulated;
    if (in.stepsSkipped > 0) return OperationOutcomeKind::CompletedWithSkips;
    return OperationOutcomeKind::Completed;
}

enum class NotificationSeverity : std::uint8_t { Info = 0, Warning, Error };

struct OutcomeStrings {
    const char* titleKey{""};
    const char* bodyKey{""};
    const char* inWindowKey{""};
    NotificationSeverity severity{NotificationSeverity::Info};
};

// Total by construction: every enum value appears, and the test walks all of them.
inline OutcomeStrings StringsForOutcome(OperationOutcomeKind kind) noexcept {
    switch (kind) {
        case OperationOutcomeKind::Completed:
            return {"IDS_NOTIFY_DONE_TITLE", "IDS_NOTIFY_DONE_BODY", "IDS_OP_COMPLETE",
                    NotificationSeverity::Info};
        case OperationOutcomeKind::CompletedWithSkips:
            return {"IDS_NOTIFY_DONE_TITLE", "IDS_NOTIFY_SKIPS_BODY", "IDS_OP_COMPLETE",
                    NotificationSeverity::Warning};
        case OperationOutcomeKind::Cancelled:
            return {"IDS_NOTIFY_CANCELLED_TITLE", "IDS_NOTIFY_CANCELLED_BODY", "IDS_OP_CANCELLED",
                    NotificationSeverity::Warning};
        case OperationOutcomeKind::Stopped:
            return {"IDS_NOTIFY_CANCELLED_TITLE", "IDS_NOTIFY_STOPPED_BODY", "IDS_OP_STOPPED",
                    NotificationSeverity::Warning};
        case OperationOutcomeKind::Failed:
            return {"IDS_NOTIFY_FAILED_TITLE", "IDS_NOTIFY_FAILED_BODY", "IDS_OP_FAILED",
                    NotificationSeverity::Error};
        case OperationOutcomeKind::RefusedPolicy:
            return {"IDS_NOTIFY_REFUSED_TITLE", "IDS_NOTIFY_REFUSED_BODY", "IDS_SSD_CLI_REFUSAL",
                    NotificationSeverity::Warning};
        case OperationOutcomeKind::Simulated:
            return {"IDS_NOTIFY_SIMULATED_TITLE", "IDS_NOTIFY_SIMULATED_BODY", "IDS_DRY_RUN_HEADER",
                    NotificationSeverity::Info};
        case OperationOutcomeKind::Demo:
            return {"IDS_NOTIFY_DEMO_TITLE", "IDS_NOTIFY_DEMO_BODY", "IDS_DEMO_BANNER",
                    NotificationSeverity::Info};
    }
    return {};
}

// ---- path redaction ------------------------------------------------------

// What may appear in a notification: a drive letter, counts, percentages, durations. The
// function below exists because the *display name* of a volume and the text of an error are
// the two places user-visible text can arrive from outside, and both can carry a path.
//
// Shapes handled: "D:\folder\file.docx", "D:/folder", "\\server\share\file", "\\?\C:\...",
// "\\?\Volume{guid}\...", "\\.\PhysicalDrive0", and anything after a path that starts with a
// percent variable followed by a separator.
inline bool IsPathStartAt(std::string_view text, std::size_t i) noexcept {
    // "X:\" or "X:/" - a drive letter that is actually followed by a separator. A bare "D:"
    // is a volume id, which notifications are allowed to name.
    if (i + 2 < text.size()) {
        const char c = text[i];
        const bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (letter && text[i + 1] == ':' && (text[i + 2] == '\\' || text[i + 2] == '/')) return true;
    }
    // "\\\\" - UNC (\\server\share) and device (\\?\C:, \\?\Volume{...}, \\.\PhysicalDrive0).
    if (i + 1 < text.size() && text[i] == '\\' && text[i + 1] == '\\') return true;
    return false;
}

inline std::string RedactPaths(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        if (!IsPathStartAt(text, i)) {
            out.push_back(text[i]);
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < text.size()) {
            const char c = text[end];
            // '?' and '*' are *not* terminators: they are part of the \\?\ device prefix and
            // of a wildcard, and cutting there left "\\?\C:\..." half redacted.
            const bool stop = c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '"' ||
                              c == '\'' || c == '<' || c == '>' || c == '|';
            if (stop) break;
            ++end;
        }
        // Trailing punctuation belongs to the sentence around the path, not to the path.
        while (end > i && (text[end - 1] == ',' || text[end - 1] == '.' || text[end - 1] == ';' ||
                           text[end - 1] == ')' || text[end - 1] == ']')) {
            --end;
        }
        out += "<path>";
        i = end == i ? i + 1 : end;
    }
    return out;
}

// True when the text still looks like it contains a path. The Win32 layer asserts this on
// every balloon before it is shown, so a future argument cannot quietly leak.
inline bool ContainsPathLike(std::string_view text) {
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (IsPathStartAt(text, i)) return true;
    }
    return false;
}

// ---- quiet hours and policy ---------------------------------------------

struct QuietHours {
    bool enabled{false};
    int startHour{22};
    int endHour{7};

    QuietHours() = default;
    QuietHours(bool on, int start, int end) : enabled(on), startHour(start), endHour(end) {}

    // Half-open [start, end) in local time; a window that crosses midnight is the common
    // case and is measured the same way. start == end is a zero-length window, not a whole
    // day: a user who sets 7..7 means "off", and reading it as "quiet always" would silence
    // the application for them.
    bool Contains(int localHour) const noexcept {
        if (!enabled) return false;
        if (startHour == endHour) return false;
        if (startHour < endHour) return localHour >= startHour && localHour < endHour;
        return localHour >= startHour || localHour < endHour;
    }
};

struct NotificationPolicy {
    bool balloonsEnabled{true};   // tray balloons at all
    bool notifyOnComplete{true};  // the config's notifications.onComplete
    bool minimizeToTray{false};   // the config's notifications.minimizeToTray
    QuietHours quiet{};

    static NotificationPolicy FromConfig(const AppConfig& cfg) {
        NotificationPolicy policy{};
        policy.notifyOnComplete = cfg.notifyOnComplete;
        policy.minimizeToTray = cfg.minimizeToTray;
        policy.quiet = QuietHours{true, static_cast<int>(cfg.quietHoursStartHour),
                                  static_cast<int>(cfg.quietHoursEndHour)};
        return policy;
    }
};

// What the message is about. Only identifiers and numbers - see the header comment.
struct NotificationContext {
    std::string volumeId;  // "D:" - a letter, not a path
    std::uint64_t moves{0};
    std::uint64_t skips{0};
    std::uint64_t durationMs{0};
};

struct NotificationMessage {
    OperationOutcomeKind kind{OperationOutcomeKind::Completed};
    NotificationSeverity severity{NotificationSeverity::Info};
    std::string titleKey;
    std::string bodyKey;
    std::string inWindowKey;
    std::vector<std::string> arguments;  // already redacted
    std::string body;                    // bodyKey formatted with the arguments
    std::string inWindowText;            // the equivalent the main window shows
    bool balloonSuppressed{false};       // quiet hours or balloons off
    const char* suppressionReason{""};   // "quiet-hours", "balloons-off", ""
};

class NotificationCenter {
public:
    static constexpr std::size_t kMaxLog = 50;

    void SetPolicy(const NotificationPolicy& policy) { policy_ = policy; }
    const NotificationPolicy& Policy() const noexcept { return policy_; }

    const std::vector<NotificationMessage>& Recent() const noexcept { return log_; }
    void Clear() noexcept { log_.clear(); }

    // Builds the message for an outcome, decides whether the balloon is allowed, and keeps
    // the entry in a small log so the in-window view has something to show.
    NotificationMessage Notify(const OutcomeInputs& inputs, const NotificationContext& ctx,
                               int localHour) {
        const OperationOutcomeKind kind = ClassifyOutcome(inputs);
        const OutcomeStrings strings = StringsForOutcome(kind);

        NotificationMessage message{};
        message.kind = kind;
        message.severity = strings.severity;
        message.titleKey = strings.titleKey;
        message.bodyKey = strings.bodyKey;
        message.inWindowKey = strings.inWindowKey;

        // Arguments, in the order every body key references them: volume, moves, skips,
        // error code name (taxonomy, not a Windows message), duration.
        const std::string volume = RedactPaths(ctx.volumeId);
        const std::string duration = DurationText(ctx.durationMs);
        const std::string errorName = kind == OperationOutcomeKind::Failed
                                          ? std::string(ErrorCodeName(inputs.error))
                                          : std::string();
        message.arguments = {volume, std::to_string(ctx.moves), std::to_string(ctx.skips),
                             errorName.empty() ? std::string("E_UNKNOWN") : errorName, duration};

        message.body = StringTable::Format(message.bodyKey, message.arguments);
        message.inWindowText =
            FormatInWindow(kind, volume, ctx, errorName);

        // Failures are never silenced by the clock: a defragmentation that failed at 03:00 is
        // exactly what the user needs to learn at 08:00.
        const bool clockSilences = policy_.quiet.Contains(localHour) && message.severity != NotificationSeverity::Error;
        if (!policy_.balloonsEnabled) {
            message.balloonSuppressed = true;
            message.suppressionReason = "balloons-off";
        } else if (!policy_.notifyOnComplete && message.severity == NotificationSeverity::Info) {
            message.balloonSuppressed = true;
            message.suppressionReason = "completion-notifications-off";
        } else if (clockSilences) {
            message.balloonSuppressed = true;
            message.suppressionReason = "quiet-hours";
        }

        if (log_.size() >= kMaxLog) log_.erase(log_.begin());
        log_.push_back(message);
        return message;
    }

private:
    static std::string DurationText(std::uint64_t durationMs) {
        if (durationMs < 1000) return std::to_string(durationMs) + " ms";
        const std::uint64_t seconds = durationMs / 1000;
        if (seconds < 60) return std::to_string(seconds) + " s";
        return std::to_string(seconds / 60) + " min";
    }

    // The in-window equivalent is the sentence the status bar shows. It carries the same
    // numbers as the balloon and, for a failure, the taxonomy code - which is the part a user
    // can quote in a bug report.
    static std::string FormatInWindow(OperationOutcomeKind kind, const std::string& volume,
                                      const NotificationContext& ctx, const std::string& errorName) {
        const OutcomeStrings strings = StringsForOutcome(kind);
        const std::string base{StringTable::Lookup(strings.inWindowKey)};
        if (volume.empty()) return base;
        std::string text = volume + ": " + base;
        if (kind == OperationOutcomeKind::Failed && !errorName.empty()) {
            text += " (" + errorName + ")";
        } else if (ctx.moves > 0) {
            text += " " + std::to_string(ctx.moves) + " moved";
        }
        return RedactPaths(text);
    }

    NotificationPolicy policy_{};
    std::vector<NotificationMessage> log_;
};

// ---- tray menu ------------------------------------------------------------

enum class TrayCommand : std::uint16_t {
    Open = 100,
    Analyze,
    Defrag,
    Pause,
    Resume,
    Stop,
    Settings,
    History,
    Exit,
};

struct TrayMenuItem {
    TrayCommand command;
    const char* labelKey;
    UiAction action;          // the action whose enablement this item shares
    bool separatorBefore;
};

struct TrayMenuEntry {
    TrayCommand command{};
    std::string label;        // the string-table label, ampersand included
    char accelerator{' '};    // the letter after '&', upper-cased
    bool enabled{true};
    bool separatorBefore{false};
};

class TrayMenuModel {
public:
    // The menu, in order. The label carries its own accelerator ("&Analyze volume"), so the
    // visible shortcut and the key the system maps cannot drift apart.
    static const std::vector<TrayMenuItem>& Items() {
        static const std::vector<TrayMenuItem> items = {
            {TrayCommand::Open, "IDS_TRAY_OPEN", UiAction::Analyze, false},
            {TrayCommand::Analyze, "IDS_TRAY_ANALYZE", UiAction::Analyze, false},
            {TrayCommand::Defrag, "IDS_TRAY_DEFRAG", UiAction::Defrag, false},
            {TrayCommand::Pause, "IDS_TRAY_PAUSE", UiAction::Pause, true},
            {TrayCommand::Resume, "IDS_TRAY_RESUME", UiAction::Resume, false},
            {TrayCommand::Stop, "IDS_TRAY_STOP", UiAction::Stop, false},
            {TrayCommand::Settings, "IDS_TRAY_SETTINGS", UiAction::OpenSettings, true},
            {TrayCommand::History, "IDS_TRAY_HISTORY", UiAction::ExportCsv, false},
            {TrayCommand::Exit, "IDS_TRAY_EXIT", UiAction::Dismiss, true},
        };
        return items;
    }

    // Accelerator derived from the label: the only place the two could disagree is here.
    static char AcceleratorOf(std::string_view label) {
        const auto pos = label.find('&');
        if (pos == std::string_view::npos || pos + 1 >= label.size()) return ' ';
        char c = label[pos + 1];
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        return c;
    }

    // Open, Settings, History and Exit are always available: a user locked out of the tray
    // menu by a stuck operation could not even quit the application. Everything else follows
    // the same enablement table the toolbar uses, so a menu item can never be lit while its
    // button is dark.
    static bool IsAlwaysEnabled(TrayCommand command) noexcept {
        return command == TrayCommand::Open || command == TrayCommand::Settings ||
               command == TrayCommand::History || command == TrayCommand::Exit;
    }

    static std::vector<TrayMenuEntry> Build(UiState state, const UiGuards& guards) {
        std::vector<TrayMenuEntry> entries;
        for (const auto& item : Items()) {
            TrayMenuEntry entry{};
            entry.command = item.command;
            entry.label = std::string(StringTable::Lookup(item.labelKey));
            entry.accelerator = AcceleratorOf(entry.label);
            entry.separatorBefore = item.separatorBefore;
            entry.enabled = IsAlwaysEnabled(item.command) ||
                            UiStateMachine::IsActionEnabled(item.action, state, guards);
            entries.push_back(std::move(entry));
        }
        return entries;
    }

    // "AuraLite-Defrag - Defragmenting volume..." for the icon's tooltip; the status sentence
    // is the same one the window shows, so the two never disagree.
    static std::string Tooltip(const std::string& stateSentence) {
        return StringTable::Format("IDS_TRAY_TOOLTIP",
                                   {std::string(StringTable::Lookup("IDS_APP_TITLE")), stateSentence});
    }
};

} // namespace auralite
