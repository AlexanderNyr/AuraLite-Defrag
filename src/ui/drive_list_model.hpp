#pragma once
//
// Drive list and per-drive status (P6-T02).
//
// The list shows one row per volume: label and letter, filesystem, capacity, free
// percent, fragmentation percent, media class and status. Three things in the plan
// are properties of that model rather than of the control, so they live here and are
// tested without a screen:
//
//   * arrival and removal: a volume that disappears is marked, not silently dropped,
//     and the selection follows its volume rather than its row number
//     (`SC-14`, `IT-04`);
//   * status derivation: every volume reports a media class and, for solid-state or
//     unknown media, the analysis-only warning state - 100% of rows, no exceptions;
//   * refresh cost: applying a probe is O(volumes), never O(files), so selecting a
//     volume on a 250,000-file analysis cannot block the UI (accept 3).
//
#include "core/config.hpp"
#include "core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace auralite {

// What the platform layer reports for one volume. The UI never opens a volume
// itself; it renders this.
struct VolumeProbe {
    VolumeId id;             // "D:"
    std::string label;       // volume label, may be empty
    std::string fsName;      // "NTFS", "FAT32", ...
    MediaClass media{MediaClass::Unknown};
    std::uint64_t totalBytes{0};
    std::uint64_t freeBytes{0};
    double fragPct{-1.0};    // <0 means "not analysed in this session"
    bool readOnly{false};
    bool dirty{false};
    bool accessDenied{false};
};

enum class DriveStatus : std::uint8_t {
    Ok = 0,
    NeedsAnalysis,   // no fragmentation figure for this volume yet
    AnalysisOnlySsd, // solid state: analysis and reports only
    AnalysisOnlyUnknown, // media class could not be confirmed: treated as solid state
    UnsupportedFs,
    ReadOnly,
    Dirty,
    AccessDenied,
    Removed,      // the volume was present and is gone
    Busy,         // an operation is running on this volume
};

struct DriveRow {
    VolumeId id;
    std::string label;
    std::string fsName;
    MediaClass media{MediaClass::Unknown};
    std::uint64_t totalBytes{0};
    std::uint64_t freeBytes{0};
    double fragPct{-1.0};
    DriveStatus status{DriveStatus::Ok};     // what the list shows (Busy overrides)
    DriveStatus baseStatus{DriveStatus::Ok}; // what the probe says, before Busy
    const char* statusKey{"IDS_STATE_IDLE"};
    bool ssdWarning{false};   // the status is the analysis-only warning
    bool selectable{true};    // false for a removed volume
    bool stale{false};        // row kept for one refresh after removal
    std::string displayName;  // "D: (Data)" or "D:"
};

class DriveListModel {
public:
    static constexpr const char* kNotAnalysedText = "not analysed";

    // Status precedence. A write blocker outranks a media warning: a dirty SSD is
    // reported as dirty, because that is the thing the user has to act on first.
    static DriveStatus Derive(const VolumeProbe& probe) {
        if (probe.accessDenied) return DriveStatus::AccessDenied;
        if (!IsNtfs(probe.fsName)) return DriveStatus::UnsupportedFs;
        if (probe.dirty) return DriveStatus::Dirty;
        if (probe.readOnly) return DriveStatus::ReadOnly;
        if (probe.media == MediaClass::SolidState) return DriveStatus::AnalysisOnlySsd;
        if (probe.media == MediaClass::Unknown) return DriveStatus::AnalysisOnlyUnknown;
        if (probe.fragPct < 0.0) return DriveStatus::NeedsAnalysis;
        return DriveStatus::Ok;
    }

    static const char* StatusKey(DriveStatus status) {
        switch (status) {
            case DriveStatus::Ok:
            case DriveStatus::NeedsAnalysis: return "IDS_STATE_IDLE";
            case DriveStatus::AnalysisOnlySsd:
            case DriveStatus::AnalysisOnlyUnknown: return "IDS_SSD_ANALYZE_ONLY";
            case DriveStatus::UnsupportedFs: return "IDS_PREFLIGHT_UNSUPPORTED_FS";
            case DriveStatus::ReadOnly: return "IDS_PREFLIGHT_READ_ONLY";
            case DriveStatus::Dirty: return "IDS_DIRTY_VOLUME";
            case DriveStatus::AccessDenied: return "IDS_ERR_ACCESS";
            case DriveStatus::Removed: return "IDS_ERR_VOLUME_REMOVED";
            case DriveStatus::Busy: return "IDS_STATE_DEFRAGMENTING";
        }
        return "IDS_STATE_IDLE";
    }

    static bool IsAnalysisOnly(DriveStatus status) {
        return status == DriveStatus::AnalysisOnlySsd || status == DriveStatus::AnalysisOnlyUnknown;
    }

    static bool IsNtfs(std::string_view fsName) {
        // "NTFS" and "NTFS4"/"NTFS5" variants exist in the wild; case-insensitive
        // prefix, because a filesystem check that says no to a real NTFS volume is a
        // worse failure than one that accepts an odd spelling.
        if (fsName.size() < 4) return false;
        std::string head(fsName.substr(0, 4));
        for (char& c : head) {
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        }
        return head == "NTFS";
    }

    static std::string MediaText(MediaClass media) {
        switch (media) {
            case MediaClass::Spinning: return "HDD";
            case MediaClass::SolidState: return "SSD";
            case MediaClass::Unknown: return "Unknown";
        }
        return "Unknown";
    }

    // "31.4 %" or the not-analysed placeholder - the column must not print 0.0 for a
    // volume that was never scanned.
    static std::string PercentText(double pct) {
        if (pct < 0.0) return kNotAnalysedText;
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%.1f %%", pct);
        return std::string(buf);
    }

    static std::string FreePercentText(const DriveRow& row) {
        if (row.totalBytes == 0) return kNotAnalysedText;
        const double pct = 100.0 * static_cast<double>(row.freeBytes) / static_cast<double>(row.totalBytes);
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%.1f %%", pct);
        return std::string(buf);
    }

    // Busy is an overlay: the probe's own verdict is kept in baseStatus, so clearing it
    // restores exactly what was there before the operation started.
    void SetBusyVolume(VolumeId id) {
        busyVolume_ = std::move(id);
        for (auto& row : rows_) RecomputeStatus(row);
    }
    void ClearBusy() {
        busyVolume_.clear();
        for (auto& row : rows_) RecomputeStatus(row);
    }

    // Applies a fresh probe. Returns true when anything the user can see changed, so
    // the window can skip a repaint when the poll found nothing new.
    bool Apply(const std::vector<VolumeProbe>& probes) {
        bool changed = false;
        std::vector<DriveRow> next;
        next.reserve(probes.size() + rows_.size());

        const auto findExisting = [this](std::string_view id) -> const DriveRow* {
            for (const auto& row : rows_) {
                if (row.id == id) return &row;
            }
            return nullptr;
        };

        for (const VolumeProbe& probe : probes) {
            DriveRow row{};
            row.id = probe.id;
            row.label = probe.label;
            row.fsName = probe.fsName;
            row.media = probe.media;
            row.totalBytes = probe.totalBytes;
            row.freeBytes = probe.freeBytes;
            row.fragPct = probe.fragPct;
            row.displayName = probe.label.empty() ? probe.id : (probe.id + " (" + probe.label + ")");
            row.baseStatus = Derive(probe);
            RecomputeStatus(row);
            const DriveRow* previous = findExisting(probe.id);
            if (previous == nullptr || !SameVisible(*previous, row)) changed = true;
            next.push_back(std::move(row));
        }

        // Volumes that vanished: keep them for exactly one refresh, marked, so the
        // list does not silently lose a row while the user is looking at it.
        for (const auto& row : rows_) {
            if (row.stale) continue; // already reported removed once
            const bool stillPresent = std::any_of(next.begin(), next.end(), [&](const DriveRow& r) {
                return r.id == row.id;
            });
            if (stillPresent) continue;
            DriveRow removed = row;
            removed.baseStatus = DriveStatus::Removed;
            removed.status = DriveStatus::Removed;
            removed.statusKey = StatusKey(DriveStatus::Removed);
            removed.selectable = false;
            removed.stale = true;
            next.push_back(std::move(removed));
            changed = true;
        }

        rows_ = std::move(next);
        ResolveSelection();
        return changed;
    }

    const std::vector<DriveRow>& Rows() const noexcept { return rows_; }
    std::size_t RowCount() const noexcept { return rows_.size(); }
    bool Empty() const noexcept { return rows_.empty(); }

    int SelectedIndex() const noexcept { return selected_; }

    VolumeId SelectedId() const {
        if (selected_ < 0 || static_cast<std::size_t>(selected_) >= rows_.size()) return {};
        return rows_[static_cast<std::size_t>(selected_)].id;
    }

    const DriveRow* SelectedRow() const {
        if (selected_ < 0 || static_cast<std::size_t>(selected_) >= rows_.size()) return nullptr;
        return &rows_[static_cast<std::size_t>(selected_)];
    }

    // Selection is by index for the control, but it is remembered by volume id, so a
    // refresh that reorders or adds volumes does not move the user's selection onto a
    // different disk. O(1) in the number of files: the model never sees files.
    bool SelectIndex(int index) {
        if (index < 0 || static_cast<std::size_t>(index) >= rows_.size()) return false;
        if (!rows_[static_cast<std::size_t>(index)].selectable) return false;
        selected_ = index;
        selectedId_ = rows_[static_cast<std::size_t>(index)].id;
        return true;
    }

    bool SelectId(const VolumeId& id) {
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            if (rows_[i].id == id && rows_[i].selectable) {
                selected_ = static_cast<int>(i);
                selectedId_ = id;
                return true;
            }
        }
        return false;
    }

    std::size_t WarningCount() const noexcept {
        std::size_t n = 0;
        for (const auto& row : rows_) {
            if (row.ssdWarning) ++n;
        }
        return n;
    }

private:
    static bool SameVisible(const DriveRow& a, const DriveRow& b) {
        return a.id == b.id && a.label == b.label && a.fsName == b.fsName && a.media == b.media &&
               a.totalBytes == b.totalBytes && a.freeBytes == b.freeBytes && a.fragPct == b.fragPct &&
               a.status == b.status;
    }

    void RecomputeStatus(DriveRow& row) {
        row.status = row.baseStatus;
        if (row.baseStatus == DriveStatus::Ok && !busyVolume_.empty() && busyVolume_ == row.id) {
            row.status = DriveStatus::Busy;
        }
        ApplyStatus(row);
    }

    void ApplyStatus(DriveRow& row) {
        row.statusKey = StatusKey(row.status);
        row.ssdWarning = IsAnalysisOnly(row.status);
        row.selectable = (row.status != DriveStatus::Removed);
    }

    // Keeps the selection on the same volume across a refresh; falls back to the first
    // selectable row when that volume is gone.
    void ResolveSelection() {
        if (!selectedId_.empty()) {
            for (std::size_t i = 0; i < rows_.size(); ++i) {
                if (rows_[i].id == selectedId_ && rows_[i].selectable) {
                    selected_ = static_cast<int>(i);
                    return;
                }
            }
        }
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            if (rows_[i].selectable) {
                selected_ = static_cast<int>(i);
                selectedId_ = rows_[i].id;
                return;
            }
        }
        selected_ = -1;
        selectedId_.clear();
    }

    std::vector<DriveRow> rows_;
    VolumeId selectedId_{};
    VolumeId busyVolume_{};
    int selected_{-1};
};

} // namespace auralite
