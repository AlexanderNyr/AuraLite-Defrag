#include "core/strings.hpp"

#include <algorithm>
#include <array>
#include <cstdio>

namespace auralite {

namespace {

struct StringEntry {
    const char* key;
    const char* text;
};

constexpr auto kStrings = std::to_array<StringEntry>({
    {"IDS_APP_TITLE", "AuraLite-Defrag"},
    {"IDS_ELEVATION_OK", "Administrator privileges active."},
    {"IDS_ELEVATION_REQUIRED", "Administrator rights are required to move data. Analysis is available without elevation."},
    {"IDS_STATE_IDLE", "Ready"},
    {"IDS_STATE_ANALYZING", "Analyzing volume..."},
    {"IDS_STATE_DEFRAGMENTING", "Defragmenting volume..."},
    {"IDS_STATE_PAUSED", "Paused"},
    {"IDS_OP_CANCELLED", "Operation cancelled."},
    {"IDS_OP_STOPPED", "Operation stopped cleanly; journal sealed."},
    {"IDS_OP_COMPLETE", "Operation completed and verified."},
    {"IDS_RESUME_OK", "Interrupted operation resumed from verified checkpoint."},

    // SSD / Media policy (§7.6)
    {"IDS_SSD_BLOCKED_TITLE", "Defragmentation is not available for this drive"},
    {"IDS_SSD_BLOCKED_BODY", "This volume is on solid-state storage, or its storage type reports no seek penalty. AuraLite-Defrag will not move data on such volumes. You can still analyse the drive and export reports."},
    {"IDS_SSD_UNKNOWN_BODY", "The storage type could not be confirmed. To protect the volume, defragmentation is disabled; analysis is available."},
    {"IDS_SSD_ANALYZE_ONLY", "Analysis only - no data will be moved."},
    {"IDS_SSD_CLI_REFUSAL", "Defragmentation refused: solid-state or unknown media. Use the analyze command instead."},
    {"IDS_SSD_NO_OVERRIDE", "This policy cannot be overridden in this version."},

    // MFT Tiers (§7.6)
    {"IDS_MFT_TIER1_OK", "The master file table was consolidated online. {0} extents were combined into one."},
    {"IDS_MFT_TIER1_UNAVAILABLE", "This Windows version does not permit consolidating the master file table online. A safer optimisation will be used instead."},
    {"IDS_MFT_TIER1_FAILED", "The online master file table operation could not be completed safely. No further metadata changes were made. See the report for details."},
    {"IDS_MFT_TIER2_APPLIED", "Space next to the master file table was cleared so future growth can stay contiguous. {0} files were relocated; the master file table itself was not moved."},
    {"IDS_MFT_TIER3_REPORT_ONLY", "The master file table could not be changed in this session. A detailed report is available, including fragmentation, zone usage, and recommended settings."},
    {"IDS_MFT_TIER4_UNAVAILABLE", "Consolidating these locked system files requires a boot-time operation, which is not available in this version. No changes were made."},
    {"IDS_MFT_CONFIRM", "Master file table operations affect critical file system metadata. A checkpoint will be created first, and a simulation report is available. Continue?"},
    {"IDS_MFT_ZONE_GUIDANCE", "Windows reserves an area for master file table growth. You can review the current reservation with fsutil behavior query mftzone. Changing it requires a restart and affects future growth. AuraLite-Defrag does not change this setting for you."},
    {"IDS_MFT_ZONE_EVACUATED", "{0} user files were moved out of the reserved area; {1} clusters are now available for master file table growth."},
    {"IDS_MFT_SKIPPED", "Metadata changes were skipped: {0}."},

    // Pre-flight & Errors
    {"IDS_PREFLIGHT_FAILED_GENERIC", "Pre-flight safety checks prevented writes on this volume."},
    {"IDS_PREFLIGHT_READ_ONLY", "This volume is read-only. Analysis is available; writes are disabled."},
    {"IDS_PREFLIGHT_BITLOCKER", "This volume is locked. Unlock it before analyzing or defragmenting."},
    {"IDS_PREFLIGHT_UNSUPPORTED_FS", "Only NTFS volumes are supported in this version."},
    {"IDS_DIRTY_VOLUME", "This volume is marked dirty. Run the Windows disk check tool, then try again."},
    {"IDS_DRY_RUN_HEADER", "Simulation - no data will be moved."},
    {"IDS_JOURNAL_RECOVERY", "An interrupted operation was found. Its checkpoint was verified; you can resume or discard it."},
    {"IDS_MFT_TIER1_SELECTED", "Tier 1: moving $MFT directly, one extent at a time."},
    {"IDS_MFT_TIER1_NEEDS_CONFIRMATION", "Tier 1 moves $MFT itself. Re-run with --confirm-mft to allow it; reporting only for now."},
    {"IDS_MFT_TIER1_CHECKPOINT", "Checkpoint written before moving an $MFT extent."},
    {"IDS_MFT_TIER1_DOWNGRADED", "An $MFT extent could not be moved; the strategy downgraded to Tier 2, which never writes to $MFT."},
    {"IDS_MFT_TIER2_SELECTED", "Tier 2: clearing space around $MFT so growth stays contiguous; $MFT itself is not moved."},
    {"IDS_NOTHING_TO_DO", "Nothing to do - the volume is already in the requested state."},
    {"IDS_DEMO_BANNER", "Simulation mode - sample data, no disks are accessed."},
    {"IDS_ERR_ANALYSIS", "An error occurred while reading volume metadata."},
    {"IDS_ERR_ACCESS", "Access was denied to one or more locked files; affected items were skipped."},
    {"IDS_ERR_STALE_BITMAP", "Some clusters changed during the operation; affected files were skipped."},
    {"IDS_ERR_MOVE_GENERIC", "A file extent could not be relocated and was skipped."},
    {"IDS_ERR_UNSUPPORTED_STREAM", "This stream type cannot be moved safely and was skipped."},
    {"IDS_ERR_FILE_VANISHED", "A file was deleted or moved externally during the operation and was skipped."},
    {"IDS_ERR_VERIFY", "Post-move integrity verification failed. Writes have been aborted and the journal has been sealed."},
    {"IDS_ERR_JOURNAL", "The operation journal could not be verified. Writes were stopped to protect volume integrity."},
    {"IDS_ERR_CONFIG", "The configuration or scenario input failed strict schema validation."},
    {"IDS_ERR_EXPORT", "Export failed before completing; no partial file was committed."},
    {"IDS_ERR_PATH", "A path failed target-volume confinement checks and was rejected."},
    {"IDS_ERR_VOLUME_REMOVED", "The target volume was dismounted or disconnected. Operation aborted."},
    {"IDS_ERR_INTERNAL", "An unexpected internal state error occurred. Operation stopped."},

    // P6-T07: reasons the settings dialog refuses a value. They are keys, not
    // sentences in the window, so the same wording appears in the log and in the CLI.
    {"IDS_STARTUP_SUMMARY", "{0}"},

    // Operation history (R-039, R-083)
    {"IDS_HISTORY_TITLE", "Operation history"},
    {"IDS_HISTORY_SEARCH_HINT", "Find by volume, mode or error code"},
    {"IDS_HISTORY_ERRORS_ONLY", "Errors and skips only"},
    {"IDS_HISTORY_EXPORT", "&Export CSV..."},
    {"IDS_HISTORY_CLOSE", "Close"},
    {"IDS_HISTORY_EMPTY", "No operations recorded yet. History is kept for {0} days and at most {1} operations."},
    {"IDS_HISTORY_STATUS", "{0} of {1} operations shown"},
    {"IDS_HISTORY_EXPORT_OK", "Exported {0} operations to:\n{1}"},
    {"IDS_HISTORY_EXPORT_FAILED", "Export failed; no partial file was committed."},
    {"IDS_HISTORY_CLEAR", "Clear history"},
    {"IDS_HISTORY_CLEAR_CONFIRM", "Delete all {0} recorded operations? The CSV export is the only copy afterwards."},
    {"IDS_NOTIFY_DONE_TITLE", "Defragmentation finished"},
    {"IDS_NOTIFY_DONE_BODY", "{0}: {1} files moved, {2} skipped, {4}."},
    {"IDS_NOTIFY_SKIPS_BODY", "{0}: {1} files moved, {2} skipped. Some items could not be moved; open the operation history for the details."},
    {"IDS_NOTIFY_CANCELLED_TITLE", "Operation cancelled"},
    {"IDS_NOTIFY_CANCELLED_BODY", "{0}: cancelled after {1} moves. The journal is sealed and the volume is consistent."},
    {"IDS_NOTIFY_STOPPED_BODY", "{0}: stopped cleanly after {1} moves. The journal is sealed."},
    {"IDS_NOTIFY_FAILED_TITLE", "Defragmentation did not finish"},
    {"IDS_NOTIFY_FAILED_BODY", "{0}: {3} after {1} moves. The volume was left consistent; the operation history has the full entry."},
    {"IDS_NOTIFY_REFUSED_TITLE", "This volume was not defragmented"},
    {"IDS_NOTIFY_REFUSED_BODY", "{0}: the volume cannot be written to under the current policy ({3}). Analysis is still available."},
    {"IDS_NOTIFY_SIMULATED_TITLE", "Simulation finished"},
    {"IDS_NOTIFY_SIMULATED_BODY", "{0}: {1} files would have been moved, {2} skipped. No data was touched."},
    {"IDS_NOTIFY_DEMO_TITLE", "Demo run finished"},
    {"IDS_NOTIFY_DEMO_BODY", "{0}: {1} files moved inside the emulator. No real volume was touched."},
    {"IDS_OP_FAILED", "Operation failed; the volume was left consistent."},
    {"IDS_TRAY_TOOLTIP", "{0} - {1}"},
    {"IDS_TRAY_OPEN", "&Open AuraLite-Defrag"},
    {"IDS_TRAY_ANALYZE", "&Analyze volume"},
    {"IDS_TRAY_DEFRAG", "&Defragment volume"},
    {"IDS_TRAY_PAUSE", "&Pause"},
    {"IDS_TRAY_RESUME", "Res&ume"},
    {"IDS_TRAY_STOP", "&Stop"},
    {"IDS_TRAY_SETTINGS", "Se&ttings..."},
    {"IDS_TRAY_HISTORY", "Operation &History..."},
    {"IDS_TRAY_EXIT", "E&xit"},
    {"IDS_TRAY_MINIMIZED_HINT", "AuraLite-Defrag keeps running in the notification area. Open it from the tray icon, or exit from its menu."},
    {"IDS_A11Y_CAT_FREE", "Free space"},
    {"IDS_A11Y_CAT_USED", "Allocated, contiguous"},
    {"IDS_A11Y_CAT_FRAG", "Allocated, fragmented"},
    {"IDS_A11Y_CAT_UNMOVABLE", "Unmovable system data"},
    {"IDS_A11Y_CAT_MFTZONE", "Reserved for the master file table"},
    {"IDS_A11Y_CAT_MFT", "Master file table"},
    {"IDS_A11Y_CAT_EXCLUDED", "Excluded by an exclusion rule"},
    {"IDS_A11Y_CAT_SELECTED", "Selected file"},
    {"IDS_A11Y_CAT_PROCESSING", "Being processed"},
    {"IDS_A11Y_MAP_TABLE", "Drive map, accessible table"},
    {"IDS_A11Y_MAP_REGION", "{0}-{1}"},
    {"IDS_DEMO_ERR_BAD_SCENARIO", "That scenario could not be read: {0}"},
    {"IDS_DEMO_ERR_NO_SCENARIOS", "No simulation scenarios were found next to the program. The built-in set is used."},
    {"IDS_DEMO_DRIVE_LABEL", "Simulation volume ({0})"},
    {"IDS_DEMO_STATUS", "Simulation mode: no real volume is open"},
    {"IDS_DEMO_BANNER_LINE", "{0}: {1}. No disk on this computer is being read or changed."},
    {"IDS_DEMO_BANNER_LABEL", "SIMULATION"},
    {"IDS_DEMO_PICKER_PROMPT", "Choose a scenario. No disk on this computer is read or changed."},
    {"IDS_DEMO_PICKER_TITLE", "Simulation scenario"},
    {"IDS_DEMO_MENU_OPEN", "Open &simulation scenario..."},
    {"IDS_A11Y_MAP_CATEGORY", "Category"},
    {"IDS_A11Y_MAP_FILE", "File"},
    {"IDS_A11Y_MAP_MORE", "{0} more regions, {1} clusters"},
    {"IDS_A11Y_ROW", "Clusters {0}: {1}"},
    {"IDS_A11Y_ROW_FILE", "Clusters {0}: {1} ({2})"},
    {"IDS_A11Y_DRIVE_LIST", "Drives"},
    {"IDS_A11Y_VIEWS", "Views"},
    {"IDS_A11Y_STATUS", "Status"},
    {"IDS_A11Y_SETTINGS", "Settings"},
    {"IDS_A11Y_OK", "OK"},
    {"IDS_A11Y_CANCEL", "Cancel"},
    {"IDS_A11Y_CLOSE", "Close"},
    {"IDS_A11Y_EXCLUSIONS", "Exclusion rules"},
    {"IDS_A11Y_DETAIL", "File details"},
    {"IDS_A11Y_MAP_HELP", "The map is a picture. Press Ctrl+T for the same information as a table."},
    {"IDS_SETTINGS_ERR_NUMBER", "This value is not a valid number."},
    {"IDS_SETTINGS_ERR_RANGE", "This value is outside the allowed range."},
    {"IDS_SETTINGS_ERR_CHOICE", "This value is not one of the allowed options."},
    {"IDS_SETTINGS_ERR_PATTERN_REQUIRED", "An exclusion rule needs a pattern, an extension or a size range."},
    {"IDS_SETTINGS_ERR_PATTERN_INVALID", "The exclusion pattern was refused by the matching engine."},
    {"IDS_SETTINGS_ERR_SIZE_RANGE", "The maximum size must not be smaller than the minimum size."},
});

} // namespace

std::string_view StringTable::Lookup(std::string_view key) noexcept {
    for (const auto& e : kStrings) {
        if (key == e.key) return e.text;
    }
    return key;
}

std::string StringTable::Format(std::string_view key, const std::vector<std::string>& args) {
    std::string out{Lookup(key)};
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string token = "{" + std::to_string(i) + "}";
        std::size_t pos = 0;
        while ((pos = out.find(token, pos)) != std::string::npos) {
            out.replace(pos, token.size(), args[i]);
            pos += args[i].size();
        }
    }
    return out;
}

std::vector<std::string_view> StringTable::AllKeys() {
    std::vector<std::string_view> keys;
    keys.reserve(kStrings.size());
    for (const auto& e : kStrings) {
        keys.emplace_back(e.key);
    }
    return keys;
}

std::string FormatInteger(std::uint64_t value, char thousandsSep) {
    std::string raw = std::to_string(value);
    std::string out;
    out.reserve(raw.size() + raw.size() / 3);
    int count = 0;
    for (auto it = raw.rbegin(); it != raw.rend(); ++it) {
        if (count > 0 && (count % 3) == 0) {
            out.push_back(thousandsSep);
        }
        out.push_back(*it);
        ++count;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::string FormatByteSize(std::uint64_t bytes, char decimalSep) {
    static constexpr const char* kUnits[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double val = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (val >= 1024.0 && unit < 4) {
        val /= 1024.0;
        ++unit;
    }
    char buf[64]{};
    if (unit == 0) {
        std::snprintf(buf, sizeof(buf), "%llu %s", static_cast<unsigned long long>(bytes), kUnits[unit]);
        return std::string(buf);
    }
    std::snprintf(buf, sizeof(buf), "%.2f %s", val, kUnits[unit]);
    std::string s(buf);
    if (decimalSep != '.') {
        for (char& c : s) {
            if (c == '.') c = decimalSep;
        }
    }
    return s;
}

std::string FormatPercent(double pct, char decimalSep) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.2f%%", pct);
    std::string s(buf);
    if (decimalSep != '.') {
        for (char& c : s) {
            if (c == '.') c = decimalSep;
        }
    }
    return s;
}

} // namespace auralite
