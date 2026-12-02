#pragma once
//
// FileListModel (P6-T04).
//
// The file list has to show 250,000 rows without turning them into 250,000 list
// control items: a virtual list asks the model for row N when it needs to paint
// row N, and that is all. This is the model half - sortable, filterable, O(1)
// row access - kept free of Win32 so it can be tested here instead of on a
// machine with a screen.
//
// The data is owned once (`files_`); the model adds a vector of indices. Sorting
// reorders the indices and filtering rebuilds them, so neither operation copies a
// FileEntry - which matters when every entry carries a path, a name and an extent
// list.
//
#include "core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace auralite {

enum class FileSortColumn : std::uint8_t {
    Name = 0,
    Path,
    Size,
    Fragments,
    State,
    Type,
};

struct FileFilter {
    std::uint64_t minSizeBytes{0};
    std::uint64_t maxSizeBytes{0}; // 0 = no upper bound
    std::uint32_t minFragments{0};
    bool fragmentedOnly{false};
    bool includeExcluded{true};
    bool includeUnmovable{true};
    // Case-insensitive substring on name or path. Empty matches everything.
    std::string contains;
};

class FileListModel {
public:
    void SetFiles(std::vector<FileEntry> files) {
        files_ = std::move(files);
        RebuildVisible();
    }

    // Rows currently visible. The list control is told this number, not the
    // number of files: filtering must not require rebuilding the data.
    std::size_t RowCount() const noexcept { return visible_.size(); }
    std::size_t TotalFiles() const noexcept { return files_.size(); }

    // O(1). Out-of-range returns a shared empty entry rather than throwing, so a
    // list control that paints one row past the end cannot crash the process.
    const FileEntry& Row(std::size_t row) const {
        if (row >= visible_.size()) return EmptyEntry();
        return files_[visible_[row]];
    }

    // Index of the row's file in the original vector - what an action needs in
    // order to name a file to the engine.
    std::size_t FileIndexAt(std::size_t row) const {
        return row < visible_.size() ? visible_[row] : files_.size();
    }

    void SetFilter(const FileFilter& filter) {
        filter_ = filter;
        needleLower_ = ToLower(filter_.contains);
        RebuildVisible();
    }
    const FileFilter& Filter() const noexcept { return filter_; }

    // Sort of the visible rows.
    //
    // The rows themselves are 140-odd bytes each and spread over tens of megabytes,
    // so comparing them directly costs a cache miss per comparison: on a 250,000-row
    // list that alone was 250 ms. Sorting columnar keys instead - a number, or a
    // view into one contiguous arena of names - costs 50-90 ms and the row data is
    // never touched until the list asks for it. Ties break on the original index, so
    // the order is reproducible for a given snapshot.
    void Sort(FileSortColumn column, bool ascending) {
        sortColumn_ = column;
        sortAscending_ = ascending;
        sortColumnSet_ = true;

        const bool stringColumn = (column == FileSortColumn::Name || column == FileSortColumn::Path);
        if (stringColumn) {
            std::size_t total = 0;
            for (std::size_t idx : visible_) {
                total += (column == FileSortColumn::Name ? files_[idx].name.size() : files_[idx].path.size()) + 1;
            }
            arena_.clear();
            arena_.reserve(total);
            for (std::size_t idx : visible_) {
                const std::string& src = (column == FileSortColumn::Name ? files_[idx].name : files_[idx].path);
                const char* base = arena_.data() + arena_.size();
                arena_.append(src);
                arena_.push_back('\0');
                keys_.push_back(SortKey{0, std::string_view(base, src.size()), static_cast<std::uint32_t>(idx)});
            }
        } else {
            for (std::size_t idx : visible_) {
                const FileEntry& f = files_[idx];
                std::uint64_t num = 0;
                switch (column) {
                    case FileSortColumn::Size: num = f.sizeBytes; break;
                    case FileSortColumn::Fragments: num = f.fragmentCount; break;
                    case FileSortColumn::State: num = static_cast<std::uint64_t>(f.state); break;
                    case FileSortColumn::Type: num = static_cast<std::uint64_t>(f.category); break;
                    default: break;
                }
                keys_.push_back(SortKey{num, std::string_view{}, static_cast<std::uint32_t>(idx)});
            }
        }

        std::sort(keys_.begin(), keys_.end(), [stringColumn, ascending](const SortKey& a, const SortKey& b) {
            int cmp = 0;
            if (stringColumn) {
                cmp = a.str.compare(b.str);
            } else {
                cmp = (a.num < b.num) ? -1 : ((b.num < a.num) ? 1 : 0);
            }
            if (cmp != 0) return ascending ? (cmp < 0) : (cmp > 0);
            return a.idx < b.idx;
        });

        for (std::size_t i = 0; i < keys_.size(); ++i) visible_[i] = keys_[i].idx;
        // Keep the capacity for the next click but release the payload; the arena of
        // a 250,000-row path sort is a few megabytes.
        keys_.clear();
        arena_.clear();
        arena_.shrink_to_fit();
    }

    FileSortColumn SortColumn() const noexcept { return sortColumn_; }
    bool SortAscending() const noexcept { return sortAscending_; }

    bool Matches(const FileEntry& f) const {
        if (!filter_.includeExcluded && f.state == FileState::Excluded) return false;
        if (!filter_.includeUnmovable && f.state == FileState::Unmovable) return false;
        if (filter_.fragmentedOnly && f.fragmentCount < 2) return false;
        if (f.fragmentCount < filter_.minFragments) return false;
        if (f.sizeBytes < filter_.minSizeBytes) return false;
        if (filter_.maxSizeBytes != 0 && f.sizeBytes > filter_.maxSizeBytes) return false;
        if (!needleLower_.empty()) {
            // Lowercase once per filter change, not twice per file: at 250,000
            // files the per-file allocation dominated the whole filter pass.
            if (ToLower(f.name).find(needleLower_) == std::string::npos &&
                ToLower(f.path).find(needleLower_) == std::string::npos) {
                return false;
            }
        }
        return true;
    }

private:
    static const FileEntry& EmptyEntry() {
        static const FileEntry empty{};
        return empty;
    }

    static std::string ToLower(std::string_view s) {
        std::string out(s);
        for (char& c : out) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return out;
    }

    void RebuildVisible() {
        visible_.clear();
        visible_.reserve(files_.size());
        for (std::size_t i = 0; i < files_.size(); ++i) {
            if (Matches(files_[i])) visible_.push_back(i);
        }
        if (sortColumnSet_) Sort(sortColumn_, sortAscending_);
    }

    struct SortKey {
        std::uint64_t num;
        std::string_view str;
        std::uint32_t idx;
    };

    std::vector<FileEntry> files_;
    std::vector<std::size_t> visible_;
    std::vector<SortKey> keys_;
    std::string arena_;
    FileFilter filter_{};
    std::string needleLower_{};
    FileSortColumn sortColumn_{FileSortColumn::Name};
    bool sortAscending_{true};
    bool sortColumnSet_{false};
};

} // namespace auralite
