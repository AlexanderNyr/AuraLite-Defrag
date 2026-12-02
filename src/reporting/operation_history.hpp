#pragma once
//
// Operation history (P6-T08, R-039/R-083, A-17 retention).
//
// One record per operation: when, which volume, which mode, fragmentation before and
// after, moves, skips, errors, duration. Three acceptance criteria are properties of this
// module rather than of the dialog:
//
//   1. 2,000 operations filter in <=100 ms - the search box cannot lag behind typing;
//   2. 100% of error rows carry a taxonomy code *and* a string key, because a history row
//      that says "error" and nothing else cannot be acted on;
//   3. retention purges exactly per A-17: by age and by count, no off-by-one at the
//      boundary, and a newer record is never dropped while an older one survives.
//
// Persistence is JSON with the same strict discipline as the config (unknown keys are an
// error, so a renamed field cannot be silently ignored), plus a CSV export that has a
// reader of its own so "0 lost / 0 duplicated" can actually be checked.
//
#include "core/error_catalog.hpp"
#include "core/json.hpp"
#include "core/result.hpp"
#include "core/types.hpp"
#include "reporting/csv_exporter.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace auralite {

struct OperationRecord {
    std::int64_t startedAtEpochSeconds{0};
    std::string volumeId;         // "D:"
    std::string mode{"Analyze"};  // Analyze, Full, Quick, FreeSpace, MoveLarge, MftTier3...
    double fragBeforePct{-1.0};   // <0 = not measured
    double fragAfterPct{-1.0};
    std::uint64_t moves{0};
    std::uint64_t skips{0};
    std::uint64_t bytesMoved{0};
    std::uint64_t durationMs{0};
    ErrorCode error{ErrorCode::Ok};
    bool dryRun{false};
    bool demo{false};

    bool ok() const noexcept { return error == ErrorCode::Ok; }

    // Taxonomy code, e.g. "E_MOVE_IO"; empty for a successful row.
    std::string_view errorCodeName() const noexcept { return ErrorCodeName(error); }

    // The string key for this row's outcome - the error's user message key, or the
    // success key. Never empty: the dialog prints its translation.
    const char* messageKey() const noexcept {
        if (error == ErrorCode::Ok) return dryRun ? "IDS_DRY_RUN_HEADER" : "IDS_OP_COMPLETE";
        return DescribeError(error).userMessageKey;
    }
};

struct HistoryFilter {
    std::string query;   // case-insensitive substring over volume, mode, code and date
    bool errorsOnly{false};
    bool errorsAndSkips{false};
    std::string volumeId;      // empty = any
    std::string mode;          // empty = any
    std::int64_t fromEpoch{0}; // 0 = unbounded
    std::int64_t toEpoch{0};   // 0 = unbounded
};

inline std::string FormatIsoUtc(std::int64_t epochSeconds) {
    const std::time_t t = static_cast<std::time_t>(epochSeconds);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1,
                  tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    return std::string(buf);
}

inline std::string HistoryPercentText(double pct) {
    if (pct < 0.0) return "not measured";
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%.2f %%", pct);
    return std::string(buf);
}

inline std::string HistoryDurationText(std::uint64_t durationMs) {
    if (durationMs < 1000) return std::to_string(durationMs) + " ms";
    char buf[48]{};
    if (durationMs < 60000) {
        std::snprintf(buf, sizeof(buf), "%.1f s", static_cast<double>(durationMs) / 1000.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu m %02llu s",
                      static_cast<unsigned long long>(durationMs / 60000ull),
                      static_cast<unsigned long long>((durationMs / 1000ull) % 60ull));
    }
    return std::string(buf);
}

class OperationHistory {
public:
    static constexpr std::size_t kMaxRecordsHardCap = 100000;
    static constexpr JsonLimits kJsonLimits{64u * 1024u * 1024u, 8u};

    const std::vector<OperationRecord>& Records() const noexcept { return records_; }
    std::size_t Size() const noexcept { return records_.size(); }
    bool Empty() const noexcept { return records_.empty(); }
    void Clear() noexcept { records_.clear(); }

    // Kept oldest-first: a record that arrives with an older timestamp is inserted where
    // it belongs, so the view never sorts 2,000 rows on every keystroke.
    void Append(OperationRecord record) {
        if (records_.size() >= kMaxRecordsHardCap) records_.erase(records_.begin());
        const auto pos = std::upper_bound(records_.begin(), records_.end(), record,
                                          [](const OperationRecord& a, const OperationRecord& b) {
                                              return a.startedAtEpochSeconds < b.startedAtEpochSeconds;
                                          });
        records_.insert(pos, std::move(record));
    }

    // A-17. A record exactly `retentionDays` old is kept; one second older is dropped.
    // `maxOperations` then trims the oldest beyond the cap. Returns how many were purged.
    std::size_t ApplyRetention(int retentionDays, std::size_t maxOperations,
                               std::int64_t nowEpochSeconds) {
        const std::size_t before = records_.size();
        if (retentionDays > 0) {
            const std::int64_t cutoff = nowEpochSeconds - static_cast<std::int64_t>(retentionDays) * 86400;
            records_.erase(std::remove_if(records_.begin(), records_.end(),
                                          [cutoff](const OperationRecord& r) {
                                              return r.startedAtEpochSeconds < cutoff;
                                          }),
                           records_.end());
        }
        if (maxOperations > 0 && records_.size() > maxOperations) {
            const std::size_t drop = records_.size() - maxOperations;
            records_.erase(records_.begin(), records_.begin() + static_cast<std::ptrdiff_t>(drop));
        }
        return before - records_.size();
    }

    // Returns indices into Records() so a view keeps a row map instead of copying.
    std::vector<std::size_t> Filter(const HistoryFilter& filter) const {
        std::vector<std::size_t> out;
        out.reserve(records_.size());
        const std::string needle = Lower(filter.query);
        const std::string volume = Lower(filter.volumeId);
        const std::string mode = Lower(filter.mode);
        for (std::size_t i = 0; i < records_.size(); ++i) {
            const OperationRecord& r = records_[i];
            if (filter.errorsOnly && r.ok()) continue;
            if (filter.errorsAndSkips && r.ok() && r.skips == 0) continue;
            if (!volume.empty() && Lower(r.volumeId) != volume) continue;
            if (!mode.empty() && Lower(r.mode) != mode) continue;
            if (filter.fromEpoch != 0 && r.startedAtEpochSeconds < filter.fromEpoch) continue;
            if (filter.toEpoch != 0 && r.startedAtEpochSeconds > filter.toEpoch) continue;
            if (!needle.empty()) {
                const std::string haystack = Lower(r.volumeId + " " + r.mode + " " +
                                                  std::string(r.errorCodeName()) + " " +
                                                  FormatIsoUtc(r.startedAtEpochSeconds));
                if (haystack.find(needle) == std::string::npos) continue;
            }
            out.push_back(i);
        }
        return out;
    }

    // ---- CSV export and its reader -----------------------------------------

    static constexpr const char* kCsvHeader =
        "schemaVersion,startedAtUtc,volume,mode,fragBeforePct,fragAfterPct,moves,skips,"
        "bytesMoved,durationMs,errorCode,messageKey,dryRun,demo";

    std::string BuildCsv() const {
        std::string out = kCsvHeader;
        out += "\r\n";
        for (const auto& r : records_) {
            out += "1,";
            out += CsvExporter::EscapeField(FormatIsoUtc(r.startedAtEpochSeconds)) + ",";
            out += CsvExporter::EscapeField(r.volumeId) + ",";
            out += CsvExporter::EscapeField(r.mode) + ",";
            out += CsvExporter::EscapeField(PercentNumber(r.fragBeforePct)) + ",";
            out += CsvExporter::EscapeField(PercentNumber(r.fragAfterPct)) + ",";
            out += std::to_string(r.moves) + ",";
            out += std::to_string(r.skips) + ",";
            out += std::to_string(r.bytesMoved) + ",";
            out += std::to_string(r.durationMs) + ",";
            out += CsvExporter::EscapeField(std::string(r.errorCodeName())) + ",";
            out += CsvExporter::EscapeField(std::string(r.messageKey())) + ",";
            out += r.dryRun ? "1" : "0";
            out += ",";
            out += r.demo ? "1" : "0";
            out += "\r\n";
        }
        return out;
    }

    // Reader half of our own writer: verifies "0 lost / 0 duplicated" rather than trusting
    // that the quoting is right.
    static Result<std::vector<OperationRecord>> ParseCsv(std::string_view csv) {
        std::vector<std::vector<std::string>> rows = SplitCsv(csv);
        if (rows.empty()) {
            return Result<std::vector<OperationRecord>>::Failure(
                MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0, "history CSV is empty"));
        }
        if (rows[0].size() != 14) {
            return Result<std::vector<OperationRecord>>::Failure(
                MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0, "history CSV header has wrong width"));
        }
        std::vector<OperationRecord> out;
        out.reserve(rows.size());
        for (std::size_t i = 1; i < rows.size(); ++i) {
            const auto& f = rows[i];
            if (f.empty()) continue;
            if (f.size() != 14) {
                return Result<std::vector<OperationRecord>>::Failure(
                    MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0, "history CSV row has wrong width"));
            }
            OperationRecord r{};
            r.startedAtEpochSeconds = ParseEpoch(f[1]);
            r.volumeId = f[2];
            r.mode = f[3];
            // A hand-edited file must be refused, not thrown on: std::stod and std::stoull
            // raise for text a user could plausibly type into a spreadsheet.
            try {
                r.fragBeforePct = f[4].empty() ? -1.0 : std::stod(f[4]);
                r.fragAfterPct = f[5].empty() ? -1.0 : std::stod(f[5]);
                r.moves = std::stoull(f[6]);
                r.skips = std::stoull(f[7]);
                r.bytesMoved = std::stoull(f[8]);
                r.durationMs = std::stoull(f[9]);
            } catch (const std::exception&) {
                return Result<std::vector<OperationRecord>>::Failure(
                    MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0, "history CSV row has a non-numeric field"));
            }
            if (!ParseErrorCode(f[10], r.error)) {
                return Result<std::vector<OperationRecord>>::Failure(
                    MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0,
                              "history CSV row names an unknown error code: " + f[10]));
            }
            r.dryRun = f[12] == "1";
            r.demo = f[13] == "1";
            out.push_back(std::move(r));
        }
        return Result<std::vector<OperationRecord>>::Success(std::move(out));
    }

    // ---- JSON persistence ---------------------------------------------------

    std::string ToJson() const {
        JsonObject root;
        root["schemaVersion"] = JsonValue{std::int64_t{1}};
        JsonArray ops;
        ops.reserve(records_.size());
        for (const auto& r : records_) {
            JsonObject o;
            o["startedAtEpochSeconds"] = JsonValue{static_cast<std::int64_t>(r.startedAtEpochSeconds)};
            o["volume"] = JsonValue{r.volumeId};
            o["mode"] = JsonValue{r.mode};
            o["fragBeforePct"] = JsonValue{r.fragBeforePct};
            o["fragAfterPct"] = JsonValue{r.fragAfterPct};
            o["moves"] = JsonValue{static_cast<std::int64_t>(r.moves)};
            o["skips"] = JsonValue{static_cast<std::int64_t>(r.skips)};
            o["bytesMoved"] = JsonValue{static_cast<std::int64_t>(r.bytesMoved)};
            o["durationMs"] = JsonValue{static_cast<std::int64_t>(r.durationMs)};
            o["errorCode"] = JsonValue{static_cast<std::int64_t>(static_cast<std::uint32_t>(r.error))};
            o["dryRun"] = JsonValue{r.dryRun};
            o["demo"] = JsonValue{r.demo};
            ops.push_back(JsonValue{std::move(o)});
        }
        root["operations"] = JsonValue{std::move(ops)};
        return DumpJson(JsonValue{std::move(root)});
    }

    Result<void> FromJson(std::string_view text) {
        auto parsed = ParseJsonStrict(text, kJsonLimits);
        if (!parsed) return Result<void>::Failure(parsed.Error());
        const JsonValue& root = parsed.Value();
        if (!root.IsObject()) {
            return Result<void>::Failure(
                MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0, "history root must be an object"));
        }
        const JsonValue* version = root.Find("schemaVersion");
        if (!version || !version->IsInt() || version->AsInt() != 1) {
            return Result<void>::Failure(
                MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0, "unsupported history schemaVersion"));
        }
        std::string unknownKey;
        if (!ValidateAllowedKeys(root.AsObject(), {"schemaVersion", "operations"}, unknownKey)) {
            return Result<void>::Failure(
                MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0, "Unknown history key: " + unknownKey));
        }
        const JsonValue* ops = root.Find("operations");
        if (!ops || !ops->IsArray()) {
            return Result<void>::Failure(
                MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0, "operations must be an array"));
        }
        std::vector<OperationRecord> next;
        next.reserve(ops->AsArray().size());
        for (const JsonValue& entry : ops->AsArray()) {
            if (!entry.IsObject()) {
                return Result<void>::Failure(
                    MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0, "history entry must be an object"));
            }
            std::string junk;
            if (!ValidateAllowedKeys(entry.AsObject(),
                                     {"startedAtEpochSeconds", "volume", "mode", "fragBeforePct",
                                      "fragAfterPct", "moves", "skips", "bytesMoved", "durationMs",
                                      "errorCode", "dryRun", "demo"},
                                     junk)) {
                return Result<void>::Failure(
                    MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0, "Unknown history field: " + junk));
            }
            const JsonValue* when = entry.Find("startedAtEpochSeconds");
            const JsonValue* volume = entry.Find("volume");
            const JsonValue* mode = entry.Find("mode");
            if (!when || !when->IsInt() || !volume || !volume->IsString() || !mode || !mode->IsString()) {
                return Result<void>::Failure(MakeError(ErrorCode::E_CONFIG_SCHEMA, {}, 0, 0,
                                                       "history entry is missing a required field"));
            }
            OperationRecord r{};
            r.startedAtEpochSeconds = when->AsInt();
            r.volumeId = volume->AsString();
            r.mode = mode->AsString();
            if (const auto* v = entry.Find("fragBeforePct"); v && v->IsDouble()) r.fragBeforePct = v->AsDouble();
            if (const auto* v = entry.Find("fragAfterPct"); v && v->IsDouble()) r.fragAfterPct = v->AsDouble();
            if (const auto* v = entry.Find("moves"); v && v->IsInt()) r.moves = static_cast<std::uint64_t>(v->AsInt());
            if (const auto* v = entry.Find("skips"); v && v->IsInt()) r.skips = static_cast<std::uint64_t>(v->AsInt());
            if (const auto* v = entry.Find("bytesMoved"); v && v->IsInt()) r.bytesMoved = static_cast<std::uint64_t>(v->AsInt());
            if (const auto* v = entry.Find("durationMs"); v && v->IsInt()) r.durationMs = static_cast<std::uint64_t>(v->AsInt());
            if (const auto* v = entry.Find("errorCode"); v && v->IsInt()) {
                r.error = static_cast<ErrorCode>(static_cast<std::uint32_t>(v->AsInt()));
            }
            if (const auto* v = entry.Find("dryRun"); v && v->IsBool()) r.dryRun = v->AsBool();
            if (const auto* v = entry.Find("demo"); v && v->IsBool()) r.demo = v->AsBool();
            next.push_back(std::move(r));
        }
        records_ = std::move(next);
        return Result<void>::Success();
    }

    // The atomic writer is the same one every export uses; only the payload differs.
    Result<void> SaveToFile(const std::filesystem::path& path) const {
        return CsvExporter::WriteFileAtomic(path, ToJson());
    }

    Result<void> LoadFromFile(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            return Result<void>::Failure(
                MakeError(ErrorCode::E_CONFIG_IO, {}, 0, 0, "cannot open the history file"));
        }
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return FromJson(text);
    }

private:
    static std::string Lower(std::string_view s) {
        std::string out(s);
        for (char& c : out) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return out;
    }

    static std::string PercentNumber(double v) {
        if (v < 0.0) return {};
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), "%.4f", v);
        return std::string(buf);
    }

    // Field widths are fixed by FormatIsoUtc, so the digits can be read directly; this
    // keeps the file free of the deprecated sscanf the wincheck gate rejects.
    static int ReadDigits(const std::string& s, std::size_t offset, std::size_t count) {
        if (offset + count > s.size()) return -1;
        int value = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const char c = s[offset + i];
            if (c < '0' || c > '9') return -1;
            value = value * 10 + (c - '0');
        }
        return value;
    }

    static std::int64_t ParseEpoch(const std::string& iso) {
        std::tm tm{};
        if (iso.size() < 19) return 0;
        const int y = ReadDigits(iso, 0, 4);
        const int mo = ReadDigits(iso, 5, 2);
        const int d = ReadDigits(iso, 8, 2);
        const int h = ReadDigits(iso, 11, 2);
        const int mi = ReadDigits(iso, 14, 2);
        const int s = ReadDigits(iso, 17, 2);
        if (y < 0 || mo < 0 || d < 0 || h < 0 || mi < 0 || s < 0) return 0;
        if (iso[4] != '-' || iso[7] != '-' || iso[10] != ' ' || iso[13] != ':' || iso[16] != ':') return 0;
        tm.tm_year = y - 1900;
        tm.tm_mon = mo - 1;
        tm.tm_mday = d;
        tm.tm_hour = h;
        tm.tm_min = mi;
        tm.tm_sec = s;
#if defined(_WIN32)
        return static_cast<std::int64_t>(_mkgmtime(&tm));
#else
        return static_cast<std::int64_t>(timegm(&tm));
#endif
    }

    // Codes missing from the catalog all answer with the fallback name "E_UNKNOWN", so the
    // search skips that name: matching it would turn an unreadable row into a concrete code.
    // Returns false when the name cannot be resolved, and the caller refuses the file.
    static bool ParseErrorCode(const std::string& name, ErrorCode& out) {
        if (name.empty() || name == "OK") {
            out = ErrorCode::Ok;
            return true;
        }
        for (std::uint32_t code = 1000; code <= 9999; ++code) {
            const auto candidate = static_cast<ErrorCode>(code);
            const auto candidateName = ErrorCodeName(candidate);
            if (candidateName == name && candidateName != "E_UNKNOWN") {
                out = candidate;
                return true;
            }
        }
        return false;
    }

    static std::vector<std::vector<std::string>> SplitCsv(std::string_view csv) {
        std::vector<std::vector<std::string>> rows;
        std::vector<std::string> row;
        std::string field;
        bool inQuotes = false;
        for (std::size_t i = 0; i < csv.size(); ++i) {
            const char c = csv[i];
            if (inQuotes) {
                if (c == '"') {
                    if (i + 1 < csv.size() && csv[i + 1] == '"') {
                        field.push_back('"');
                        ++i;
                    } else {
                        inQuotes = false;
                    }
                } else {
                    field.push_back(c);
                }
                continue;
            }
            if (c == '"') {
                inQuotes = true;
            } else if (c == ',') {
                row.push_back(std::move(field));
                field.clear();
            } else if (c == '\n') {
                row.push_back(std::move(field));
                field.clear();
                rows.push_back(std::move(row));
                row.clear();
            } else if (c != '\r') {
                field.push_back(c);
            }
        }
        if (!field.empty() || !row.empty()) {
            row.push_back(std::move(field));
            rows.push_back(std::move(row));
        }
        return rows;
    }

    std::vector<OperationRecord> records_;
};

} // namespace auralite
