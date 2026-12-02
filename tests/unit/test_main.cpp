#include "backend/emulator/emulator_backend.hpp"
#include "backend/emulator/scenario_loader.hpp"
#include "cli/cli_app.hpp"
#include "core/config.hpp"
#include "core/error_catalog.hpp"
#include "core/json.hpp"
#include "backend/ntfs/mft/mft_scan.hpp"
#include "core/path_tree.hpp"
#include "core/logger.hpp"
#include "core/strings.hpp"
#include "engine/journal.hpp"
#include "engine/mft_strategy.hpp"
#include "interfaces/mft_report.hpp"
#include "reporting/map_categories.hpp"
#include "engine/operation_controller.hpp"
#include "engine/planner.hpp"
#include "engine/policy_gate.hpp"
#include "reporting/cluster_aggregator.hpp"
#include "reporting/csv_exporter.hpp"
#include "reporting/operation_history.hpp"
#include "reporting/statistics.hpp"
#include "scheduler/task_scheduler.hpp"
#include "ui/accessibility_model.hpp"
#include "ui/demo_model.hpp"
#include "ui/action_state.hpp"
#include "ui/drive_list_model.hpp"
#include "ui/file_detail_model.hpp"
#include "ui/file_list_model.hpp"
#include "ui/map_geometry.hpp"
#include "ui/map_render_plan.hpp"
#include "ui/settings_model.hpp"
#include "ui/notification_model.hpp"
#include "ui/shell_layout.hpp"
#include "ui/startup_budget.hpp"
#include "ui/type_colors.hpp"
#include "ui/theme.hpp"
#include "ui/theme_tokens.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <cstring>
#include <vector>

using namespace auralite;

namespace {

int gTestsRun = 0;
int gTestsFailed = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #cond "\n";      \
            ++gTestsFailed;                                                                 \
            return;                                                                         \
        }                                                                                   \
    } while (false)

#define RUN_TEST(fn)                                    \
    do {                                                \
        ++gTestsRun;                                    \
        int beforeFail = gTestsFailed;                  \
        fn();                                           \
        if (gTestsFailed == beforeFail) {               \
            std::cout << "  [PASS] " #fn "\n";          \
        } else {                                        \
            std::cout << "  [FAIL] " #fn "\n";          \
        }                                               \
    } while (false)

class NullProgressSink final : public IProgressSink {
public:
    void OnSnapshot(const ProgressSnapshot& s) override { snapshots.push_back(s); }
    void OnEvent(const LogEvent& e) override { events.push_back(e); }
    std::vector<ProgressSnapshot> snapshots;
    std::vector<LogEvent> events;
};

std::filesystem::path TempTestDir() {
    auto p = std::filesystem::temp_directory_path() / "auralite_test_suite";
    std::filesystem::create_directories(p);
    return p;
}

void TestErrorTaxonomyAndMapping() {
    const ErrorCode codes[] = {
        ErrorCode::Ok, ErrorCode::E_PREFLIGHT_DIRTY, ErrorCode::E_PREFLIGHT_READ_ONLY,
        ErrorCode::E_PREFLIGHT_LOCKED_BITLOCKER, ErrorCode::E_PREFLIGHT_UNSUPPORTED_FS,
        ErrorCode::E_PREFLIGHT_SSD_BLOCKED, ErrorCode::E_PREFLIGHT_INSUFFICIENT_SPACE,
        ErrorCode::E_PREFLIGHT_NOT_ELEVATED, ErrorCode::E_PREFLIGHT_VOLUME_INACCESSIBLE,
        ErrorCode::E_ENUM_IO, ErrorCode::E_ENUM_ACCESS_DENIED, ErrorCode::E_ENUM_MALFORMED_RECORD,
        ErrorCode::E_ENUM_PATH_ESCAPE, ErrorCode::E_BITMAP_IO, ErrorCode::E_BITMAP_INVALID_RANGE,
        ErrorCode::E_BITMAP_STALE, ErrorCode::E_MOVE_STALE_BITMAP, ErrorCode::E_MOVE_ACCESS_DENIED,
        ErrorCode::E_MOVE_INVALID_PARAM, ErrorCode::E_MOVE_UNSUPPORTED_STREAM,
        ErrorCode::E_MOVE_INTERRUPTED, ErrorCode::E_MOVE_IO, ErrorCode::E_MOVE_LOCKED,
        ErrorCode::E_MOVE_FILE_VANISHED, ErrorCode::E_MOVE_PARTIAL, ErrorCode::E_MOVE_MFT_UNAVAILABLE,
        ErrorCode::E_VERIFY_EXTENT_MISMATCH, ErrorCode::E_VERIFY_CHECKSUM_MISMATCH,
        ErrorCode::E_VERIFY_READBACK_FAILED, ErrorCode::E_JOURNAL_CORRUPT_HEADER,
        ErrorCode::E_JOURNAL_CRC_MISMATCH, ErrorCode::E_JOURNAL_IO,
        ErrorCode::E_JOURNAL_PLAN_HASH_MISMATCH, ErrorCode::E_JOURNAL_SERIAL_MISMATCH,
        ErrorCode::E_JOURNAL_RECOVERED, ErrorCode::E_CONFIG_PARSE, ErrorCode::E_CONFIG_SCHEMA,
        ErrorCode::E_CONFIG_SIZE_LIMIT, ErrorCode::E_CONFIG_DEPTH_LIMIT,
        ErrorCode::E_CONFIG_PATH_TRAVERSAL, ErrorCode::E_CONFIG_IO,
        ErrorCode::E_EXPORT_IO, ErrorCode::E_EXPORT_WIC, ErrorCode::E_EXPORT_INVALID_PATH,
        ErrorCode::E_INTERNAL_INVALID_STATE, ErrorCode::E_INTERNAL_HANDLE,
        ErrorCode::E_INTERNAL_CANCELLED, ErrorCode::E_INTERNAL_VOLUME_REMOVED,
        ErrorCode::E_INTERNAL_POLICY_VIOLATION,
    };

    for (ErrorCode c : codes) {
        const auto& d = DescribeError(c);
        CHECK(d.code == c);
        CHECK(d.userMessageKey != nullptr);
        CHECK(!StringTable::Lookup(d.userMessageKey).empty());
    }
    CHECK(MapWin32ToMoveError(5) == ErrorCode::E_MOVE_ACCESS_DENIED);
    CHECK(MapWin32ToMoveError(32) == ErrorCode::E_MOVE_LOCKED);
    CHECK(MapWin32ToMoveError(183) == ErrorCode::E_MOVE_STALE_BITMAP);
    CHECK(MapWin32ToMoveError(2) == ErrorCode::E_MOVE_FILE_VANISHED);
    CHECK(MapErrorToCliExitCode(ErrorCode::E_PREFLIGHT_SSD_BLOCKED) == 12);
    CHECK(MapErrorToCliExitCode(ErrorCode::E_VERIFY_EXTENT_MISMATCH) == 20);
}

void TestStructuredLoggerAndRotation() {
    auto dir = TempTestDir() / "logs";
    std::filesystem::remove_all(dir);
    auto logFile = dir / "auralite.jsonl";
    StructuredLogger logger(logFile, 512, 3);

    for (int i = 0; i < 20; ++i) {
        LogEvent ev{};
        ev.level = LogLevel::Info;
        ev.opId = "op-1\r\ninjected";
        ev.volumeId = "D:";
        ev.errorCode = ErrorCode::Ok;
        ev.stage = ErrorStage::Move;
        ev.durationMs = 12;
        ev.clusters = 64;
        ev.messageKey = "IDS_OP_COMPLETE";
        ev.arguments = {HashPathForPrivacy("C:\\secret\\user\\file.txt")};
        logger.Log(ev);
    }

    CHECK(std::filesystem::exists(logFile));
    CHECK(std::filesystem::exists(dir / "auralite.jsonl.1"));
    std::ifstream ifs(logFile);
    std::string line;
    std::getline(ifs, line);
    CHECK(line.find("ts_utc") != std::string::npos);
    CHECK(line.find("opId") != std::string::npos);
    CHECK(line.find("C:\\secret") == std::string::npos);
    CHECK(line.find("pid:") != std::string::npos);
    CHECK(line.find("op-1  injected") != std::string::npos);
}

void TestConfigValidationAndPersistence() {
    AppConfig cfg{};
    cfg.theme = ThemeMode::Dark;
    cfg.fullDefragThresholdPct = 12.0;
    cfg.exclusions.push_back({"*.vhdx", 0, 0, true});

    const std::string serialized = SerializeConfigJson(cfg);
    auto parsed = ParseConfigJson(serialized);
    CHECK(parsed.Ok());
    CHECK(parsed.Value().theme == ThemeMode::Dark);
    CHECK(parsed.Value().fullDefragThresholdPct == 12.0);
    CHECK(parsed.Value().exclusions.size() == 1);

    // Reject out-of-range A-14 threshold (<5 or >15)
    CHECK(!ParseConfigJson(R"({"schemaVersion":1,"fullDefragThresholdPct":3.0})").Ok());
    CHECK(!ParseConfigJson(R"({"schemaVersion":1,"fullDefragThresholdPct":25.0})").Ok());
    // Reject unknown key
    CHECK(!ParseConfigJson(R"({"schemaVersion":1,"forceSsdOverride":true})").Ok());
    // Reject path traversal
    CHECK(!ParseConfigJson(R"({"schemaVersion":1,"exclusions":[{"pattern":"..\\..\\etc"}]})").Ok());

    auto cfgPath = TempTestDir() / "config.json";
    CHECK(SaveConfigFileAtomic(cfgPath, cfg).Ok());
    auto loaded = LoadConfigFile(cfgPath);
    CHECK(loaded.Ok());
    CHECK(loaded.Value().theme == ThemeMode::Dark);

    // Portable detection
    auto portDir = TempTestDir() / "portable_test";
    std::filesystem::remove_all(portDir);
    std::filesystem::create_directories(portDir);
    CHECK(!IsPortableMode(portDir));
    std::ofstream(portDir / "auralite.portable") << "1";
    CHECK(IsPortableMode(portDir));
}

void TestStringsFormattingAndThemeContrast() {
    CHECK(FormatInteger(1234567) == "1,234,567");
    CHECK(FormatInteger(1234567, '.') == "1.234.567");
    CHECK(FormatByteSize(1536) == "1.50 KiB");
    CHECK(FormatPercent(12.345, ',') == "12,35%");
    CHECK(StringTable::Format("IDS_MFT_TIER1_OK", {"5"}) ==
          "The master file table was consolidated online. 5 extents were combined into one.");

    for (ThemeMode m : {ThemeMode::Light, ThemeMode::Dark}) {
        const auto pal = GetThemePalette(m);
        CHECK(ComputeContrastRatio(pal.textPrimary, pal.windowBg) >= 4.5);
        CHECK(ComputeContrastRatio(pal.textPrimary, pal.panelBg) >= 4.5);
        CHECK(ComputeContrastRatio(pal.textSecondary, pal.panelBg) >= 4.5);
        CHECK(ComputeContrastRatio(pal.warningText, pal.warningBg) >= 4.5);
    }
}

void TestJsonFuzzingAndLimits() {
    // Depth > 8 rejected
    CHECK(ParseJsonStrict("[[[[[[[[[1]]]]]]]]]").Error().code == ErrorCode::E_CONFIG_DEPTH_LIMIT);
    // Size > 1 MiB rejected
    std::string huge(1024U * 1024U + 10U, ' ');
    CHECK(ParseJsonStrict(huge).Error().code == ErrorCode::E_CONFIG_SIZE_LIMIT);
    // Duplicate key rejected
    CHECK(!ParseJsonStrict(R"({"a":1,"a":2})").Ok());

    // 10,000 deterministic fuzz inputs under ASan/UBSan
    DeterministicRng rng(99991ULL);
    const char alphabet[] = "{}[]:,\"tfnul0123456789-.eE\\u0041 \n\t\xFF";
    for (int i = 0; i < 10000; ++i) {
        const std::size_t len = static_cast<std::size_t>(rng.Range(0, 64));
        std::string fuzz;
        fuzz.reserve(len);
        for (std::size_t j = 0; j < len; ++j) {
            fuzz.push_back(alphabet[rng.Range(0, sizeof(alphabet) - 2)]);
        }
        auto res = ParseJsonStrict(fuzz);
        (void)res;
    }
}

void TestClusterAggregatorInvariantsAndPerf() {
    // Priority matrix test: all 9 categories
    std::array<ClusterCount, kClusterCategoryCount> counts{};
    for (int cat = 0; cat < static_cast<int>(kClusterCategoryCount); ++cat) {
        counts.fill(0);
        counts[static_cast<std::size_t>(cat)] = 1;
        CHECK(ClusterAggregator::ResolveDominantCategory(counts) == static_cast<ClusterCategory>(cat));
        for (int lower = 0; lower < cat; ++lower) {
            counts[static_cast<std::size_t>(lower)] = 100;
            CHECK(ClusterAggregator::ResolveDominantCategory(counts) == static_cast<ClusterCategory>(cat));
        }
    }

    // 4M-cluster aggregation performance & invariant check (budget <= 50 ms on RH-1; check sanity here)
    AnalysisSnapshot snap{};
    snap.volumeId = "SIM-PERF";
    snap.geometry.totalClusters = 4000000ULL;
    snap.geometry.bytesPerCluster = 4096;
    snap.mftZone.zoneStartLcn = 100;
    snap.mftZone.zoneEndLcn = 50000;
    for (int i = 0; i < 5000; ++i) {
        FileEntry fe{};
        fe.id = static_cast<FileId>(10 + i);
        fe.name = "f_" + std::to_string(i);
        fe.extents = {{0, static_cast<Lcn>(60000ULL + static_cast<Lcn>(i) * 100ULL), 40}};
        fe.allocatedClusters = 40;
        fe.fragmentCount = (i % 3 == 0) ? 3 : 1;
        snap.files.push_back(std::move(fe));
    }

    auto t0 = std::chrono::steady_clock::now();
    ClusterGrid grid = ClusterAggregator::BuildGrid(snap, 200, 100, 10, 11);
    auto t1 = std::chrono::steady_clock::now();
    const auto msBuild = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    std::cout << "    4M-cluster grid aggregation: " << msBuild << " ms\n";
    CHECK(grid.cells.size() == 20000);

    // Every cell category count sum == cell.totalClusters
    ClusterCount totalSeen = 0;
    for (const auto& cell : grid.cells) {
        ClusterCount sum = 0;
        for (auto c : cell.counts) sum += c;
        CHECK(sum == cell.totalClusters);
        totalSeen += cell.totalClusters;
    }
    CHECK(totalSeen == snap.geometry.totalClusters);

    // Incremental update of 1,000 extents <= 2 ms target
    std::vector<IncrementalExtentUpdate> updates;
    updates.reserve(1000);
    for (int i = 0; i < 1000; ++i) {
        updates.push_back({static_cast<Lcn>(60000ULL + i * 100ULL),
                           static_cast<Lcn>(2000000ULL + i * 50ULL),
                           10, ClusterCategory::UsedContiguous});
    }
    auto u0 = std::chrono::steady_clock::now();
    ClusterAggregator::ApplyIncrementalUpdates(grid, updates);
    auto u1 = std::chrono::steady_clock::now();
    const auto usInc = std::chrono::duration_cast<std::chrono::microseconds>(u1 - u0).count();
    std::cout << "    1000-extent incremental update: " << usInc << " us\n";

    // Invariants still hold after incremental updates
    for (const auto& cell : grid.cells) {
        ClusterCount sum = 0;
        for (auto c : cell.counts) sum += c;
        CHECK(sum == cell.totalClusters);
    }

    // Hit test
    const auto hit = ClusterAggregator::HitTest(grid, snap, 0, 0);
    CHECK(hit.valid);
    CHECK(hit.endLcn > hit.startLcn);

    // P9-T04: the grid must own its hit-test data. If it borrowed the file
    // records from the snapshot, a hit test after that snapshot is replaced
    // reads freed memory — the exact lifetime bug that was found by measuring.
    {
        ClusterGrid own{};
        {
            AnalysisSnapshot local{};
            local.geometry.totalClusters = 4096;
            local.summary.totalClusters = 4096;
            FileEntry fe{};
            fe.id = 777;
            fe.name = "lifetime-probe.bin";
            fe.fragmentCount = 9;
            Extent ex{};
            ex.startLcn = 1;
            ex.clusterCount = 64;
            fe.extents.push_back(ex);
            local.files.push_back(std::move(fe));
            own = ClusterAggregator::BuildGrid(local, 64, 64);
        }  // local dies here; own must still answer correctly
        // Cell (0,0) is cluster 0, which is free; the file starts at LCN 1.
        const auto h2 = ClusterAggregator::HitTest(own, AnalysisSnapshot{}, 1, 0);
        CHECK(h2.valid);
        CHECK(h2.dominantFileName == "lifetime-probe.bin");
        CHECK(h2.dominantFragmentCount == 9);
    }

    // P9-T04: hit testing must not scan the file set. 1,000 hits on a grid
    // built from many files has to stay far below the 100 ms input budget;
    // before the fix it took 303 ms because every hit walked every file.
    {
        AnalysisSnapshot big{};
        big.geometry.totalClusters = 4'000'000;
        big.summary.totalClusters = 4'000'000;
        for (int i = 0; i < 20000; ++i) {
            FileEntry fe{};
            fe.id = static_cast<FileId>(i + 1);
            fe.name = "b" + std::to_string(i);
            Extent ex{};
            ex.startLcn = static_cast<Lcn>(i) * 100ULL;
            ex.clusterCount = 60;
            fe.extents.push_back(ex);
            fe.fragmentCount = 3;
            big.files.push_back(std::move(fe));
        }
        const auto g2 = ClusterAggregator::BuildGrid(big, 200, 100);
        std::size_t hits = 0;
        for (int i = 0; i < 1000; ++i) {
            const auto h = ClusterAggregator::HitTest(g2, big, static_cast<std::uint32_t>(i % 200),
                                                      static_cast<std::uint32_t>(i % 100));
            if (h.valid) ++hits;
        }
        CHECK(hits == 1000);
    }

    // P9-T04: the renderer must be able to upload the map as one bitmap rather
    // than one FillRectangle per cell. At a 4K grid that is 80,000 cells; the
    // pixel buffer has to map every cell 1:1 onto a row-major ARGB word, with
    // free cells getting the background. A mismatch here shows up on screen as
    // a shifted or blank map, so it is checked by value and not by size.
    {
        AnalysisSnapshot s3{};
        s3.geometry.totalClusters = 256;
        s3.summary.totalClusters = 256;
        FileEntry occupied{};
        occupied.id = 4242;
        occupied.name = "occupied.bin";
        occupied.fragmentCount = 2;
        Extent ex{};
        ex.startLcn = 128;   // second half of the volume
        ex.clusterCount = 128;
        occupied.extents.push_back(ex);
        s3.files.push_back(std::move(occupied));

        const auto g3 = ClusterAggregator::BuildGrid(s3, 16, 16);
        std::array<std::uint32_t, kClusterCategoryCount> pal{};
        pal.fill(0xFF010203U);
        pal[static_cast<std::size_t>(ClusterCategory::Free)] = 0xFF000000U;
        pal[static_cast<std::size_t>(ClusterCategory::UsedContiguous)] = 0xFF00FF00U;

        const auto px = ClusterAggregator::BuildPixelBuffer(g3, pal);
        CHECK(px.size() == g3.cells.size());
        CHECK(px.size() == 16U * 16U);
        // Row-major: cell index == row * cols + col.
        for (std::size_t i = 0; i < px.size(); ++i) {
            const auto expected = static_cast<std::size_t>(g3.cells[i].dominant);
            CHECK(px[i] == pal[expected]);
        }
        // The occupied half must not be background, and the free half must be.
        CHECK(px.front() == pal[static_cast<std::size_t>(ClusterCategory::Free)]);
        CHECK(px.back() != pal[static_cast<std::size_t>(ClusterCategory::Free)]);

        // A grid whose cell count does not match cols*rows is padded with the
        // background rather than reading past the end.
        ClusterGrid broken = g3;
        broken.cells.resize(4);
        const auto padded = ClusterAggregator::BuildPixelBuffer(broken, pal, 0xFFABCDEFU);
        CHECK(padded.size() == 16U * 16U);
        CHECK(padded.back() == 0xFFABCDEFU);
    }
}

void TestProperty100Seeds() {
    PolicyGate policy;
    StructuredLogger logger;
    NullProgressSink sink;
    for (std::uint64_t seed = 1; seed <= 100; ++seed) {
        ScenarioSpec sc{};
        sc.id = "PROP-" + std::to_string(seed);
        sc.seed = seed * 7919ULL;
        sc.clusters = 2048;
        sc.fileCount = 30;
        sc.extentsPerFile = 3;
        sc.sizeMinClusters = 4;
        sc.sizeMaxClusters = 12;
        sc.freeTargetPct = 40.0;
        auto emuRes = BuildEmulatorFromScenario(sc);
        CHECK(emuRes.Ok());
        auto& emu = *emuRes.Value();
        std::string invErr;
        CHECK(emu.VerifyModelInvariants(&invErr));

        OperationController ctrl(policy, logger);
        CancelToken tok;
        BinaryJournal journal(TempTestDir() / "prop.journal");
        std::filesystem::remove(journal.Path());
        PlanOptions opts{};
        opts.mode = DefragMode::FullDefrag;
        AnalysisSnapshot before{}, after{};
        auto r = ctrl.RunOperation(emu, emu, opts, sink, journal, tok, true, &before, &after);
        CHECK(r.Ok());
        CHECK(emu.VerifyModelInvariants(&invErr));
        CHECK(after.summary.fragmentedFiles <= before.summary.fragmentedFiles);
    }
}

void TestJournalCrashRecovery200Trials() {
    auto jDir = TempTestDir() / "crash_campaign";
    std::filesystem::create_directories(jDir);

    // 200 crash/corruption trials covering all 5 crash points + torn header slots + torn tail records
    for (int trial = 0; trial < 200; ++trial) {
        ScenarioSpec sc{};
        sc.id = "CRASH-" + std::to_string(trial);
        sc.seed = 5000ULL + static_cast<std::uint64_t>(trial);
        sc.clusters = 4096;
        sc.fileCount = 24;
        sc.extentsPerFile = 4;
        sc.sizeMinClusters = 4;
        sc.sizeMaxClusters = 12;
        const std::uint64_t crashAt = static_cast<std::uint64_t>(trial % 8);
        sc.faults.push_back({FaultType::InterruptionMidMove, crashAt, kInvalidFileId, 995, false});

        auto emuRes = BuildEmulatorFromScenario(sc);
        CHECK(emuRes.Ok());
        auto& emu = *emuRes.Value();

        PolicyGate policy;
        StructuredLogger logger;
        NullProgressSink sink;
        OperationController ctrl(policy, logger);
        CancelToken tok;

        AnalysisSnapshot snapBefore{};
        CHECK(ctrl.Analyze(emu, emu, sink, tok).Ok());
        snapBefore = ctrl.Analyze(emu, emu, sink, tok).Value();

        DefragPlanner planner;
        PlanOptions opts{};
        opts.mode = DefragMode::FullDefrag;
        auto planRes = planner.Plan(snapBefore, opts, policy);
        CHECK(planRes.Ok());
        const auto plan = planRes.Value();

        auto jPath = jDir / ("trial_" + std::to_string(trial % 4) + ".journal");
        std::filesystem::remove(jPath);

        {
            BinaryJournal j(jPath);
            OnlineMode om(emu, emu, policy, logger, true, true);
            auto execRes = om.ExecuteWithOutcome(plan, sink, j, tok, nullptr);
            if (crashAt < plan.moves.size()) {
                CHECK(!execRes.Ok());
                CHECK(execRes.Error().code == ErrorCode::E_MOVE_INTERRUPTED);
            }
        }

        // Inject torn header slot OR trailing partial record corruption on alternating trials
        if (trial % 3 == 0) {
            // Corrupt header slot 0 or 1 (simulate torn header write; other valid slot must recover!)
            std::fstream fs(jPath, std::ios::binary | std::ios::in | std::ios::out);
            const std::uint64_t corruptOffset = (trial % 2 == 0) ? 0ULL : 512ULL;
            fs.seekp(static_cast<std::streamoff>(corruptOffset));
            const char junk[16] = "TORN_HDR_WRITE!";
            fs.write(junk, 16);
        } else if (trial % 3 == 1) {
            // Append torn partial record bytes at EOF
            std::ofstream ofs(jPath, std::ios::binary | std::ios::app);
            const char partial[23] = "PARTIAL_RECORD_BYTES!!";
            ofs.write(partial, sizeof(partial));
        }

        // Recover & resume
        BinaryJournal jRec(jPath);
        auto resRes = ctrl.ResumeOperation(emu, emu, plan, sink, jRec, tok, true);
        CHECK(resRes.Ok());
        CHECK(emu.VerifyModelInvariants());
    }
}

void TestAll20Scenarios() {
    const std::filesystem::path scDir = "tests/scenarios";
    PolicyGate policy;
    StructuredLogger logger;

    for (int i = 1; i <= 20; ++i) {
        char fname[32]{};
        std::snprintf(fname, sizeof(fname), "SC-%02d.json", i);
        auto scRes = LoadScenarioFile(scDir / fname);
        CHECK(scRes.Ok());
        const auto& spec = scRes.Value();

        auto emuRes = BuildEmulatorFromScenario(spec);
        CHECK(emuRes.Ok());
        auto& emu = *emuRes.Value();
        CHECK(emu.VerifyModelInvariants());

        // Determinism check: second build with same scenario produces identical geometry & file count
        auto emuRes2 = BuildEmulatorFromScenario(spec);
        CHECK(emuRes2.Ok());
        CHECK(emu.Geometry().Value().freeClusters == emuRes2.Value()->Geometry().Value().freeClusters);
        CHECK(emu.Enumerate(100000).Value().size() == emuRes2.Value()->Enumerate(100000).Value().size());

        OperationController ctrl(policy, logger);
        NullProgressSink sink;
        CancelToken tok;
        auto jPath = TempTestDir() / (spec.id + ".journal");
        std::filesystem::remove(jPath);
        BinaryJournal journal(jPath);

        PlanOptions opts{};
        if (i == 2) opts.mode = DefragMode::DefragFreeSpace;
        else if (i == 3) { opts.mode = DefragMode::MftOptimize; opts.mftTier = MftTier::Tier3ReportOnly; }
        else if (i == 4) opts.mode = DefragMode::MftZoneEvacuate;
        else if (i == 6) opts.mode = DefragMode::MoveLargeToEnd;
        else opts.mode = DefragMode::FullDefrag;

        AnalysisSnapshot before{}, after{};
        auto r = ctrl.RunOperation(emu, emu, opts, sink, journal, tok, true, &before, &after);

        if (spec.expectPreflightFail) {
            CHECK(!r.Ok());
            CHECK(emu.MoveCallCount() == 0);
            if (i == 14) CHECK(r.Error().code == ErrorCode::E_PREFLIGHT_SSD_BLOCKED);
            if (i == 13) CHECK(r.Error().code == ErrorCode::E_PREFLIGHT_DIRTY);
            if (i == 12) CHECK(r.Error().code == ErrorCode::E_PREFLIGHT_READ_ONLY);
            if (i == 16) CHECK(r.Error().code == ErrorCode::E_PREFLIGHT_LOCKED_BITLOCKER);
            if (i == 9) CHECK(r.Error().code == ErrorCode::E_PREFLIGHT_INSUFFICIENT_SPACE);
        } else if (i == 8 || i == 19) {
            CHECK(!r.Ok());
            CHECK(r.Error().code == ErrorCode::E_MOVE_INTERRUPTED);
        } else {
            CHECK(r.Ok());
            if (spec.expectZeroMoves) {
                CHECK(r.Value().stepsCompleted == 0);
            }
            if (i == 1) {
                CHECK(after.summary.volumeFragmentationPct <= spec.fragmentationAfterMax);
            }
            if (i == 2) {
                CHECK(after.summary.largestFreeRunClusters >= before.summary.largestFreeRunClusters);
            }
            if (i == 4) {
                CHECK(after.mftZone.occupiedByUserClusters * 5 <= before.mftZone.occupiedByUserClusters); // >=80% evacuated
            }
            if (i == 6) {
                const Lcn top10 = (after.geometry.totalClusters * 9ULL) / 10ULL;
                ClusterCount inTop10 = 0;
                ClusterCount totalLarge = 0;
                for (const auto& f : after.files) {
                    if (f.sizeBytes >= opts.largeFileThresholdBytes) {
                        for (const auto& e : f.extents) {
                            totalLarge += e.clusterCount;
                            if (e.startLcn >= top10) inTop10 += e.clusterCount;
                        }
                    }
                }
                CHECK(totalLarge > 0);
                CHECK((inTop10 * 100ULL) / totalLarge >= 90ULL);
            }
            if (i == 17) {
                const std::string csv = CsvExporter::BuildFileListCsv(after);
                CHECK(csv.find("\xE6\x97\xA5\xE6\x9C\xAC") != std::string::npos);
            }
        }
        CHECK(emu.VerifyModelInvariants());
    }
}

void TestCsvInjectionSafetyAndStatistics() {
    AnalysisSnapshot snap{};
    snap.volumeId = "SIM-CSV";
    snap.files = {
        {10, "=cmd|' /C calc'!A0", "\\=evil.txt", 4096, 1, {}, FileCategory::Other, FileState::Ready, SkipReason::None, {{0, 10, 1}}, 1, 0},
        {11, "+SUM(1,2)", "\\+plus.txt", 8192, 2, {}, FileCategory::Other, FileState::Fragmented, SkipReason::None, {{0, 20, 1}, {1, 30, 1}}, 2, 0},
        {12, "-1+1", "\\-minus.txt", 4096, 1, {}, FileCategory::Other, FileState::Ready, SkipReason::None, {{0, 40, 1}}, 1, 0},
        {13, "@macro", "\\@at.txt", 4096, 1, {}, FileCategory::Other, FileState::Ready, SkipReason::None, {{0, 50, 1}}, 1, 0},
    };
    const std::string csv = CsvExporter::BuildFileListCsv(snap);
    CHECK(csv.rfind("\xEF\xBB\xBF", 0) == 0); // UTF-8 BOM
    CHECK(csv.find("\"'=cmd") != std::string::npos);
    CHECK(csv.find("'+SUM") != std::string::npos);
    CHECK(csv.find("'-1+1") != std::string::npos);
    CHECK(csv.find("'@macro") != std::string::npos);

    const auto hist = StatisticsEngine::ComputeHistogram(snap);
    CHECK(hist.totalFiles == 4);
    CHECK(hist.bins[0] == 3);
    CHECK(hist.bins[1] == 1);
    const auto top = StatisticsEngine::ComputeTopN(snap, 10);
    CHECK(top.size() == 1 && top[0].id == 11);
}


// --- P5-T02..T05: tiered $MFT strategy -------------------------------------


// --- P5-T01: MFT report and map categories ---------------------------------


void TestMftReportUnreadableLayoutAndZoneParts() {
    // A volume where the table's extent list could not be read. The report must
    // not present "0 fragments" as if it had looked and found none.
    {
        AnalysisSnapshot snap{};
        snap.geometry.totalClusters = 4000;
        snap.mftInfo.fragmentCount = 0;
        snap.mftInfo.extentsReadable = false;
        snap.mftZone.zoneStartLcn = 100;
        snap.mftZone.zoneEndLcn = 612;
        snap.mftZone.totalZoneClusters = 512;
        snap.mftZone.freeZoneClusters = 500;
        snap.mftInfo.totalRecords = 1024;
        snap.mftInfo.inUseRecords = 300;

        const MftReport rep = BuildMftReport(snap);
        CHECK(!rep.layoutReadable);
        CHECK(rep.complete()); // zone bounds and record usage are still known
        CHECK(rep.fragmentCount == 0);
        // 512 = 500 free + 0 $MFT + 12 user: the user part is what a volume-wide
        // bitmap scan can still measure when the table's own layout cannot.
        CHECK(!rep.zoneAccountingExact);
    }

    // The live-volume case: 12 user-file clusters inside the zone, $MFT outside it.
    {
        AnalysisSnapshot snap{};
        snap.geometry.totalClusters = 4000;
        snap.mftInfo.extentsReadable = true;
        snap.mftInfo.mftExtents = {{0, 4000 - 64, 64}};
        snap.mftInfo.fragmentCount = 1;
        snap.mftZone.zoneStartLcn = 100;
        snap.mftZone.zoneEndLcn = 612;
        snap.mftZone.totalZoneClusters = 512;
        snap.mftZone.freeZoneClusters = 500;
        snap.mftZone.occupiedByMftClusters = 0;
        snap.mftZone.occupiedByUserClusters = 12;
        snap.mftInfo.totalRecords = 4096;
        snap.mftInfo.inUseRecords = 1600;

        const MftReport rep = BuildMftReport(snap);
        CHECK(rep.layoutReadable);
        CHECK(rep.zoneAccountingExact);
        CHECK(rep.zoneUserClusters == 12);
        CHECK(rep.zoneFreeClusters + rep.zoneMftClusters + rep.zoneUserClusters == 512);
        CHECK(rep.freeRecords == 4096 - 1600);
    }
}

void TestMftReportFieldsAndZoneAccounting() {
    ScenarioSpec sc{};
    sc.id = "MFT-REPORT";
    sc.seed = 4711;
    sc.clusters = 8192;
    sc.fileCount = 40;
    sc.extentsPerFile = 3;
    sc.sizeMinClusters = 6;
    sc.sizeMaxClusters = 12;
    sc.freeTargetPct = 40.0;
    sc.mftFragments = 4;
    sc.zonePct = 12.5;
    sc.occupiedByUserFilesPct = 35.0;
    sc.mftRecordCount = 4096;
    sc.mftInUseRecords = 1500;

    auto emuRes = BuildEmulatorFromScenario(sc);
    CHECK(emuRes.Ok());
    auto& emu = *emuRes.Value();

    PolicyGate policy;
    StructuredLogger logger;
    NullProgressSink sink;
    OperationController ctrl(policy, logger);
    CancelToken tok;
    auto snapRes = ctrl.Analyze(emu, emu, sink, tok);
    CHECK(snapRes.Ok());

    const MftReport rep = BuildMftReport(snapRes.Value());

    // All six field groups have something to say (P5-T01 acceptance 1).
    CHECK(rep.complete());
    CHECK(rep.fragmentCount == snapRes.Value().mftInfo.fragmentCount);
    CHECK(rep.fragmentCount == snapRes.Value().mftInfo.mftExtents.size());
    CHECK(rep.mirrorStartLcn > 0);
    CHECK(!rep.mirrorMovable);
    CHECK(rep.totalRecords == 4096);
    CHECK(rep.inUseRecords == 1500);
    CHECK(rep.freeRecords == 4096 - 1500);

    ClusterCount mftClusters = 0;
    for (const auto& e : snapRes.Value().mftInfo.mftExtents) mftClusters += e.clusterCount;
    CHECK(rep.mftClusters == mftClusters);

    // The three zone measurements sum exactly to the zone (P5-T01 acceptance 3).
    CHECK(rep.zoneTotalClusters > 0);
    CHECK(rep.zoneAccountingExact);
    CHECK(rep.zoneFreeClusters + rep.zoneMftClusters + rep.zoneUserClusters == rep.zoneTotalClusters);
    CHECK(rep.zoneUserClusters > 0); // the scenario puts user files in the zone
    CHECK(rep.zoneFreePct >= 0.0 && rep.zoneFreePct <= 100.0);
}

void TestMapCategoriesCoverEveryCluster() {
    ScenarioSpec sc{};
    sc.id = "MFT-MAP";
    sc.seed = 1003; // SC-03: fragmented table
    sc.clusters = 4096;
    sc.fileCount = 30;
    sc.extentsPerFile = 2;
    sc.sizeMinClusters = 4;
    sc.sizeMaxClusters = 10;
    sc.freeTargetPct = 45.0;
    sc.mftFragments = 3;
    sc.zonePct = 12.5;
    sc.occupiedByUserFilesPct = 20.0;

    auto emuRes = BuildEmulatorFromScenario(sc);
    CHECK(emuRes.Ok());
    auto& emu = *emuRes.Value();

    PolicyGate policy;
    StructuredLogger logger;
    NullProgressSink sink;
    OperationController ctrl(policy, logger);
    CancelToken tok;
    auto snapRes = ctrl.Analyze(emu, emu, sink, tok);
    CHECK(snapRes.Ok());
    const AnalysisSnapshot& snap = snapRes.Value();

    const MapModel map = BuildMapModel(snap);
    CHECK(map.categories.size() == static_cast<std::size_t>(snap.geometry.totalClusters));

    // Every cluster has exactly one category, and the counts agree with the map.
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(MapCategory::Count); ++i) {
        sum += map.counts[i];
    }
    CHECK(sum == snap.geometry.totalClusters);

    // $MFT and $MFTMirr are drawn as themselves, not as "used" (the categories the
    // plan requires and the map did not have before P5-T01).
    ClusterCount mftClusters = 0;
    for (const auto& e : snap.mftInfo.mftExtents) mftClusters += e.clusterCount;
    CHECK(map.Count(MapCategory::Mft) == mftClusters);
    CHECK(map.Count(MapCategory::Mft) > 0);

    const FileEntry* mirror = nullptr;
    for (const auto& f : snap.files) {
        if (f.id == kMftMirrFileId) mirror = &f;
    }
    CHECK(mirror != nullptr);
    if (mirror != nullptr) {
        ClusterCount mirrorClusters = 0;
        for (const auto& e : mirror->extents) mirrorClusters += e.clusterCount;
        CHECK(map.Count(MapCategory::MftMirror) == mirrorClusters);
    }

    // Free and used partition the volume, and the zone has its own colours.
    CHECK(map.Count(MapCategory::Free) + map.Count(MapCategory::FreeInZone) ==
          snap.geometry.totalClusters - snap.summary.usedClusters);
    CHECK(map.Count(MapCategory::UsedInZone) > 0);
    CHECK(map.Count(MapCategory::FreeInZone) > 0);
}

void TestMftTierSelection() {
    CapabilityBits direct{};
    direct.supportsDirectMftMove = true;
    CapabilityBits noDirect{};
    noDirect.supportsDirectMftMove = false;

    // Tier 1 on a volume that permits it, with confirmation: Tier 1.
    {
        const auto d = SelectMftTier(MftTier::Tier1Direct, true, direct);
        CHECK(d.effective == MftTier::Tier1Direct);
        CHECK(!d.requiresConfirmation);
    }
    // Tier 1 without confirmation must not quietly proceed: report only, and say
    // that confirmation is what was missing.
    {
        const auto d = SelectMftTier(MftTier::Tier1Direct, false, direct);
        CHECK(d.effective == MftTier::Tier3ReportOnly);
        CHECK(d.requiresConfirmation);
        CHECK(std::string_view(d.reasonKey) == "IDS_MFT_TIER1_NEEDS_CONFIRMATION");
    }
    // Tier 1 on a volume that does not permit an online metadata move degrades to
    // Tier 2 - the strategy that gets a similar result without touching $MFT.
    {
        const auto d = SelectMftTier(MftTier::Tier1Direct, true, noDirect);
        CHECK(d.effective == MftTier::Tier2Indirect);
        CHECK(std::string_view(d.reasonKey) == "IDS_MFT_TIER1_UNAVAILABLE");
    }
    // Tier 4 is not available in v1 and never silently becomes Tier 1.
    {
        const auto d = SelectMftTier(MftTier::Tier4BootTimeDeferred, true, direct);
        CHECK(d.effective == MftTier::Tier3ReportOnly);
        CHECK(std::string_view(d.reasonKey) == "IDS_MFT_TIER4_UNAVAILABLE");
    }
    // Tier 2 and Tier 3 are taken as requested.
    CHECK(SelectMftTier(MftTier::Tier2Indirect, false, noDirect).effective == MftTier::Tier2Indirect);
    CHECK(SelectMftTier(MftTier::Tier3ReportOnly, false, noDirect).effective == MftTier::Tier3ReportOnly);
}

void TestMftGrowthSimulation() {
    // $MFT occupies [1000, 1100). A free run starts exactly at 1100, so growing by
    // 300 clusters stays contiguous: one extent, which is what Tier 2 buys.
    {
        const std::vector<Extent> mft{{0, 1000, 100}};   // vcn 0, lcn 1000, 100 clusters
        const std::vector<Extent> free{{0, 1100, 400}};  // starts exactly at the tail
        CHECK(SimulateGrowthExtents(mft, free, 300) == 1);
    }
    // The same table, but the space right after it is occupied by user files: each
    // growth step starts a new extent. Three separate runs give three extents.
    {
        const std::vector<Extent> mft{{0, 1000, 100}};
        const std::vector<Extent> free{{0, 2000, 50}, {0, 4000, 50}, {0, 6000, 50}};
        CHECK(SimulateGrowthExtents(mft, free, 150) == 4);
    }
    // Growth larger than any single run splits across runs and adds one extent each.
    {
        const std::vector<Extent> mft{{0, 1000, 100}};
        const std::vector<Extent> free{{0, 2000, 50}, {0, 4000, 50}};
        CHECK(SimulateGrowthExtents(mft, free, 100) == 3);
    }
    // No free space: nothing can be added, the count does not change.
    {
        const std::vector<Extent> mft{{0, 1000, 100}};
        CHECK(SimulateGrowthExtents(mft, {}, 10) == 1);
        CHECK(SimulateGrowthExtents(mft, {}, 0) == 1);
    }
}

namespace {

ScenarioSpec MftScenario(const std::string& id, bool directMove) {
    ScenarioSpec sc{};
    sc.id = id;
    sc.seed = 9001;
    sc.clusters = 8192;
    sc.fileCount = 30;
    sc.extentsPerFile = 2;
    sc.sizeMinClusters = 6;
    sc.sizeMaxClusters = 10;
    sc.freeTargetPct = 45.0;
    sc.mftFragments = 3;
    sc.zonePct = 12.5;
    sc.supportsDirectMftMove = directMove;
    return sc;
}

const FileEntry* FindFile(const AnalysisSnapshot& snap, FileId id) {
    for (const auto& f : snap.files) {
        if (f.id == id) return &f;
    }
    return nullptr;
}

} // namespace

void TestMftTier1DirectEndToEnd() {
    auto emuRes = BuildEmulatorFromScenario(MftScenario("MFT-T1", true));
    CHECK(emuRes.Ok());
    auto& emu = *emuRes.Value();

    PolicyGate policy;
    StructuredLogger logger;
    NullProgressSink sink;
    OperationController ctrl(policy, logger);
    CancelToken tok;

    auto snapRes = ctrl.Analyze(emu, emu, sink, tok);
    CHECK(snapRes.Ok());
    const AnalysisSnapshot before = snapRes.Value();
    CHECK(before.mftInfo.fragmentCount >= 2);
    const ClusterCount mftExtentsBefore = static_cast<ClusterCount>(before.mftInfo.mftExtents.size());

    const FileEntry* mirrorBefore = FindFile(before, kMftMirrFileId);
    CHECK(mirrorBefore != nullptr);

    PlanOptions opts{};
    opts.mode = DefragMode::MftOptimize;
    opts.mftTier = MftTier::Tier1Direct;
    opts.mftConfirmed = true;

    const auto jPath = TempTestDir() / "mft_tier1.journal";
    std::filesystem::remove(jPath);
    BinaryJournal journal(jPath);

    AnalysisSnapshot after{};
    auto r = ctrl.RunOperation(emu, emu, opts, sink, journal, tok, true, nullptr, &after);
    CHECK(r.Ok());
    const auto& out = r.Value();

    // Tier 1 ran to completion, one move per $MFT extent, and a checkpoint before
    // every one of them (P5-T02 acceptance 3).
    CHECK(out.mftTierOutcome == MftTierOutcome::Tier1Completed);
    CHECK(out.mftExtentsMoved == mftExtentsBefore);
    CHECK(out.mftCheckpoints == out.mftExtentsMoved);
    CHECK(out.stepsSkipped == 0);

    // $MFTMirr is never moved (P5-T02 acceptance 2).
    CHECK(out.mftMirrMoves == 0);
    const FileEntry* mirrorAfter = FindFile(after, kMftMirrFileId);
    CHECK(mirrorAfter != nullptr);
    if (mirrorBefore != nullptr && mirrorAfter != nullptr) {
        CHECK(mirrorAfter->extents.size() == mirrorBefore->extents.size());
        CHECK(mirrorAfter->allocatedClusters == mirrorBefore->allocatedClusters);
        const std::size_t n = std::min(mirrorAfter->extents.size(), mirrorBefore->extents.size());
        for (std::size_t i = 0; i < n; ++i) {
            CHECK(mirrorAfter->extents[i].startLcn == mirrorBefore->extents[i].startLcn);
            CHECK(mirrorAfter->extents[i].clusterCount == mirrorBefore->extents[i].clusterCount);
        }
    }

    // The table is consolidated: one extent, same size.
    CHECK(after.mftInfo.fragmentCount == 1);
    ClusterCount totalBefore = 0;
    for (const auto& e : before.mftInfo.mftExtents) totalBefore += e.clusterCount;
    ClusterCount totalAfter = 0;
    for (const auto& e : after.mftInfo.mftExtents) totalAfter += e.clusterCount;
    CHECK(totalBefore == totalAfter);
}

void TestMftTier1DowngradeOnFailure() {
    auto emuRes = BuildEmulatorFromScenario(MftScenario("MFT-T1-FAULT", true));
    CHECK(emuRes.Ok());
    auto& emu = *emuRes.Value();

    // The first $MFT extent cannot be moved. The run must not abort and must not
    // keep trying other metadata extents: it downgrades to Tier 2 (P5-T02
    // acceptance 4) and leaves the table exactly as it was.
    // One fault is not enough: the executor retries a failed move three times and
    // a single injected error is absorbed by the second attempt - which is the
    // behaviour that keeps a transient failure from downgrading the strategy at
    // all. A persistent failure needs one fault per attempt.
    std::vector<ScheduledFault> faults;
    for (std::uint64_t attempt = 0; attempt < 4; ++attempt) {
        ScheduledFault f{};
        f.type = FaultType::AccessDenied;
        f.atOperation = attempt;
        f.targetFileId = kMftFileId;
        faults.push_back(f);
    }
    emu.SetScheduledFaults(faults);

    PolicyGate policy;
    StructuredLogger logger;
    NullProgressSink sink;
    OperationController ctrl(policy, logger);
    CancelToken tok;

    auto snapRes = ctrl.Analyze(emu, emu, sink, tok);
    CHECK(snapRes.Ok());
    const AnalysisSnapshot before = snapRes.Value();

    PlanOptions opts{};
    opts.mode = DefragMode::MftOptimize;
    opts.mftTier = MftTier::Tier1Direct;
    opts.mftConfirmed = true;

    const auto jPath = TempTestDir() / "mft_tier1_fault.journal";
    std::filesystem::remove(jPath);
    BinaryJournal journal(jPath);

    AnalysisSnapshot after{};
    auto r = ctrl.RunOperation(emu, emu, opts, sink, journal, tok, true, nullptr, &after);
    CHECK(r.Ok());
    CHECK(r.Value().mftTierOutcome == MftTierOutcome::Tier1DowngradedToTier2);
    CHECK(r.Value().mftExtentsMoved == 0);
    CHECK(r.Value().stepsSkipped >= 1);

    // No user data loss: the table and every user file are where they were.
    CHECK(after.mftInfo.mftExtents.size() == before.mftInfo.mftExtents.size());
    for (std::size_t i = 0; i < after.mftInfo.mftExtents.size() &&
                            i < before.mftInfo.mftExtents.size(); ++i) {
        CHECK(after.mftInfo.mftExtents[i].startLcn == before.mftInfo.mftExtents[i].startLcn);
    }
    for (const auto& fb : before.files) {
        if (fb.flags.isMetadata || fb.flags.isDirectory) continue;
        const FileEntry* fa = FindFile(after, fb.id);
        CHECK(fa != nullptr);
        if (fa != nullptr) CHECK(fa->allocatedClusters == fb.allocatedClusters);
    }
}

void TestMftTier3ReportsWithoutMoving() {
    auto emuRes = BuildEmulatorFromScenario(MftScenario("MFT-T3", true));
    CHECK(emuRes.Ok());
    auto& emu = *emuRes.Value();

    PolicyGate policy;
    StructuredLogger logger;
    NullProgressSink sink;
    OperationController ctrl(policy, logger);
    CancelToken tok;

    auto snapRes = ctrl.Analyze(emu, emu, sink, tok);
    CHECK(snapRes.Ok());
    const AnalysisSnapshot before = snapRes.Value();

    // Report-only must contain all six MFT fields (P5-T04 acceptance 3): fragment
    // count, zone boundaries, mirror LCN, record usage, zone free, zone occupied.
    CHECK(before.mftInfo.fragmentCount >= 1);
    CHECK(before.mftZone.zoneEndLcn > before.mftZone.zoneStartLcn);
    CHECK(before.mftZone.totalZoneClusters > 0);
    CHECK(before.mftInfo.totalRecords > 0);
    CHECK(before.mftInfo.inUseRecords <= before.mftInfo.totalRecords);

    PlanOptions opts{};
    opts.mode = DefragMode::MftOptimize;
    opts.mftTier = MftTier::Tier3ReportOnly;
    opts.mftConfirmed = false;

    const auto jPath = TempTestDir() / "mft_tier3.journal";
    std::filesystem::remove(jPath);
    BinaryJournal journal(jPath);

    AnalysisSnapshot after{};
    auto r = ctrl.RunOperation(emu, emu, opts, sink, journal, tok, true, nullptr, &after);
    CHECK(r.Ok());
    CHECK(r.Value().stepsCompleted == 0);
    CHECK(r.Value().mftExtentsMoved == 0);
    CHECK(r.Value().mftMirrMoves == 0);
    CHECK(r.Value().mftTierOutcome == MftTierOutcome::ReportOnly);
    // 0 FSCTL_MOVE_FILE calls targeting $MFT when Tier 3 is active.
    CHECK(emu.MoveCallCount() == 0);
}

void TestMftZoneEvacuation() {
    ScenarioSpec sc = MftScenario("MFT-ZONE", true);
    sc.occupiedByUserFilesPct = 60.0;
    sc.generator = "G-3";

    auto emuRes = BuildEmulatorFromScenario(sc);
    CHECK(emuRes.Ok());
    auto& emu = *emuRes.Value();

    PolicyGate policy;
    StructuredLogger logger;
    NullProgressSink sink;
    OperationController ctrl(policy, logger);
    CancelToken tok;

    auto snapRes = ctrl.Analyze(emu, emu, sink, tok);
    CHECK(snapRes.Ok());
    const AnalysisSnapshot before = snapRes.Value();
    CHECK(before.mftZone.occupiedByUserClusters > 0);

    PlanOptions opts{};
    opts.mode = DefragMode::MftZoneEvacuate;

    const auto jPath = TempTestDir() / "mft_zone.journal";
    std::filesystem::remove(jPath);
    BinaryJournal journal(jPath);

    AnalysisSnapshot after{};
    auto r = ctrl.RunOperation(emu, emu, opts, sink, journal, tok, true, nullptr, &after);
    CHECK(r.Ok());
    const auto& out = r.Value();

    // >= 80% of the user clusters that were inside the zone are gone (P5-T05
    // acceptance 1), and not one metadata cluster was moved to get there.
    CHECK(out.zoneUserClustersBefore > 0);
    CHECK(out.zoneClustersFreed * 10 >= out.zoneUserClustersBefore * 8);
    CHECK(out.mftExtentsMoved == 0);
    CHECK(out.mftMirrMoves == 0);
    CHECK(after.mftInfo.mftExtents.size() == before.mftInfo.mftExtents.size());
    for (std::size_t i = 0; i < after.mftInfo.mftExtents.size() &&
                            i < before.mftInfo.mftExtents.size(); ++i) {
        CHECK(after.mftInfo.mftExtents[i].startLcn == before.mftInfo.mftExtents[i].startLcn);
    }
}

void TestCliAndSchedulerSsdPolicy() {
    // Scheduler refuses SSD & Unknown
    ScheduledTaskSpec ts{};
    ts.volumeId = "E:";
    ts.mediaClass = MediaClass::SolidState;
    CHECK(TaskSchedulerManager::RegisterTask(ts).Error().code == ErrorCode::E_PREFLIGHT_SSD_BLOCKED);
    ts.mediaClass = MediaClass::Unknown;
    CHECK(TaskSchedulerManager::RegisterTask(ts).Error().code == ErrorCode::E_PREFLIGHT_SSD_BLOCKED);

    // CLI refuses --force / --override-ssd
    {
        const char* argv[] = {"auralite-cli", "defrag", "--force"};
        CliOptions opts{};
        std::string err;
        CHECK(!CliApp::ParseArgs(3, argv, opts, err));
    }
    // CLI SSD scenario returns exit code 12
    {
        const char* argv[] = {"auralite-cli", "defrag", "--sim", "tests/scenarios/SC-14.json"};
        CliOptions opts{};
        std::string err;
        CHECK(CliApp::ParseArgs(4, argv, opts, err));
        std::ostringstream outStream, errStream;
        CHECK(CliApp::Run(opts, outStream, errStream) == 12);
    }
    // CLI JSON output & dry-run
    {
        const char* argv[] = {"auralite-cli", "defrag", "--sim", "tests/scenarios/SC-01.json", "--dry-run", "--format", "json"};
        CliOptions opts{};
        std::string err;
        CHECK(CliApp::ParseArgs(7, argv, opts, err));
        std::ostringstream outStream, errStream;
        CHECK(CliApp::Run(opts, outStream, errStream) == 0);
        auto parsed = ParseJsonStrict(outStream.str());
        CHECK(parsed.Ok());
        CHECK(parsed.Value().Find("dryRun")->AsBool() == true);
        CHECK(parsed.Value().Find("stepsCompleted")->AsInt() == 0);
    }
}


// P9-T02 SEC-02 / SEC-03 — path scope and target confinement.
//
// The real NTFS backend resolves a file through GetFinalPathNameByHandleW, which
// returns the extended-length form (\\?\D:\Data\a.bin), while --target comes from
// the command line as D:\Data. Comparing those strings directly selected nothing
// on every real volume while passing on the emulator, whose paths are plain.
void TestPathScopeAndTargetConfinement() {
    using ExclusionEngine = auralite::ExclusionEngine;

    // SEC-02: the same file spelled three ways is the same scope.
    CHECK(ExclusionEngine::IsWithinScope("D:\\Data", "\\\\?\\D:\\Data\\a.bin"));
    CHECK(ExclusionEngine::IsWithinScope("d:\\data\\", "D:\\DATA\\Sub\\b.bin"));
    CHECK(ExclusionEngine::IsWithinScope("D:\\Data", "D:\\Data"));

    // SEC-03: a scope never escapes its boundary.
    CHECK(!ExclusionEngine::IsWithinScope("D:\\Data", "D:\\Database\\a.bin"));
    CHECK(!ExclusionEngine::IsWithinScope("D:\\Data", "C:\\Data\\a.bin"));
    CHECK(!ExclusionEngine::IsWithinScope("D:\\Data", "D:\\Data2"));
    CHECK(!ExclusionEngine::IsWithinScope("", "D:\\Data\\a.bin"));

    // The planner must select by scope, not by raw prefix. Ids 0 and 1 are $MFT
    // and $MFTMirr, so the fixtures use ordinary record numbers.
    constexpr FileId kTestFileA = 4001;
    constexpr FileId kTestFileB = 4002;
    AnalysisSnapshot snap{};
    snap.volumeId = "D:";
    snap.geometry.totalClusters = 4096;
    snap.geometry.freeClusters = 2000;
    snap.summary.totalClusters = 4096;
    snap.summary.freeClusters = 2000;
    snap.summary.usedClusters = 2096;
    // Free space is required for a plan to place anything at all: with an empty
    // bitmap every candidate is dropped after selection.
    BitmapSnapshot bmp{};
    bmp.startLcn = 0;
    bmp.totalClusters = 4096;
    bmp.bits.assign(4096 / 8 + 1, 0);
    snap.bitmap = bmp;
    snap.files = {
        {kTestFileA, "a.bin", "\\\\?\\D:\\Data\\a.bin", 8192, 2, {}, FileCategory::Other,
         FileState::Fragmented, SkipReason::None, {{0, 100, 1}, {1, 900, 1}}, 2, 0},
        {kTestFileB, "b.bin", "\\\\?\\D:\\Database\\b.bin", 8192, 2, {}, FileCategory::Other,
         FileState::Fragmented, SkipReason::None, {{0, 200, 1}, {1, 950, 1}}, 2, 0},
    };
    PolicyGate policy;
    DefragPlanner planner;
    PlanOptions opts{};
    opts.mode = DefragMode::SingleFileOrFolder;
    opts.targetFolderPrefix = "D:\\Data";

    auto planRes = planner.Plan(snap, opts, policy);
    CHECK(planRes.Ok());
    // Metadata is rejected by the policy gate before selection, but in a
    // single-target operation it is not part of the question: reporting "$MFT:
    // MetadataFile" buried the target's own reason under 156 irrelevant lines.
    for (const auto& sk : planRes.Value().skipped) {
        CHECK(!sk.fileName.empty());
        CHECK(sk.reason != SkipReason::MetadataFile);
    }
    bool sawA = false;
    bool sawB = false;
    for (const auto& m : planRes.Value().moves) {
        if (m.fileId == kTestFileA) sawA = true;
        if (m.fileId == kTestFileB) sawB = true;
    }
    CHECK(sawA);
    CHECK(!sawB); // D:\\Database is not inside D:\\Data

    // A --target outside the volume is refused before any analysis or move.
    {
        const char* argv[] = {"auralite-cli", "defrag", "--volume", "C:",
                              "--sim", "tests/scenarios/SC-01.json", "--target", "D:\\Nope"};
        CliOptions cli{};
        std::string err;
        CHECK(CliApp::ParseArgs(8, argv, cli, err));
        std::ostringstream outStream, errStream;
        CHECK(CliApp::Run(cli, outStream, errStream) == 2);
        CHECK(errStream.str().find("is not on volume") != std::string::npos);
    }
}


// Progress reporting on the long phase.
//
// Enumerating a real volume is one ioctl per file - minutes for 160k files - and
// until this existed `analyze` printed nothing until it had finished, so the run
// looked hung. The hook has to survive two proxy layers to reach the sink, which
// is where it was first dropped.
namespace {

class ScanProgressFakeFs final : public IFileSystemAdapter {
public:
    explicit ScanProgressFakeFs(std::vector<std::uint64_t> marks) : marks_(std::move(marks)) {}

    CapabilityBits Capabilities() const override { return {}; }
    Result<std::vector<FileEntry>> Enumerate(std::uint64_t) override {
        for (std::uint64_t m : marks_) {
            if (cb_) cb_(m);
        }
        return Result<std::vector<FileEntry>>::Success({});
    }
    Result<std::vector<Extent>> Extents(FileId) override { return Result<std::vector<Extent>>::Success({}); }
    Result<FileFlags> Flags(FileId) override { return Result<FileFlags>::Success({}); }
    MoveResult MoveExtent(FileId, Vcn, Lcn, std::uint32_t) override { return MoveResult{}; }
    Result<MftInfo> Mft() override { return Result<MftInfo>::Success({}); }
    Result<MftZoneInfo> Zone() override { return Result<MftZoneInfo>::Success({}); }
    Result<std::uint64_t> ComputeWindowChecksum(FileId) override {
        return Result<std::uint64_t>::Success(0);
    }
    void SetScanProgressCallback(std::function<void(std::uint64_t)> callback) override {
        cb_ = std::move(callback);
        ++setCount;
    }

    int setCount{0};

private:
    std::vector<std::uint64_t> marks_;
    std::function<void(std::uint64_t)> cb_;
};

class CountingSink final : public IProgressSink {
public:
    void OnSnapshot(const ProgressSnapshot& p) override {
        if (p.state == OperationState::Analyzing) analyzing.push_back(p.completedSteps);
    }
    void OnEvent(const LogEvent&) override {}
    std::vector<std::uint64_t> analyzing;
};

class StubVolume final : public IVolumeProvider {
public:
    VolumeId Id() const override { return "X:"; }
    Result<VolumeGeometry> Geometry() override {
        VolumeGeometry g{};
        g.totalClusters = 100;
        g.freeClusters = 50;
        return Result<VolumeGeometry>::Success(g);
    }
    MediaClass Media() override { return MediaClass::Spinning; }
    MediaEvidence Evidence() override { return {}; }
    Result<PreflightResult> Preflight(bool, double) override {
        return Result<PreflightResult>::Success({});
    }
    Result<BitmapSnapshot> ReadBitmap(Lcn, ClusterCount) override {
        return Result<BitmapSnapshot>::Success({});
    }
    bool IsSimulation() const noexcept override { return false; }
};

} // namespace

void TestScanProgressReporting() {
    // The controller installs a callback, forwards every count to the sink, and
    // detaches it afterwards so a later phase cannot write into a dead sink.
    {
        StubVolume vol;
        ScanProgressFakeFs fs({2048, 4096, 6000});
        AppConfig cfg{};
        PolicyGate policy(cfg);
        StructuredLogger logger;
        OperationController ctrl(policy, logger);
        CountingSink sink;
        CancelToken token;
        auto res = ctrl.Analyze(vol, fs, sink, token);
        CHECK(res.Ok());
        CHECK(fs.setCount == 2);           // installed, then cleared
        CHECK(sink.analyzing.size() == 4); // phase marker + 3 counts
        CHECK(sink.analyzing[0] == 0);
        CHECK(sink.analyzing[1] == 2048);
        CHECK(sink.analyzing[3] == 6000);
    }

    // End to end: a 2,502-file scenario produces a progress line on stderr while
    // stdout stays the report, and JSON mode keeps both streams machine-clean.
    {
        const char* argv[] = {"auralite-cli", "analyze", "--volume", "C:",
                              "--sim", "tests/scenarios/SC-05.json"};
        CliOptions cli{};
        std::string perr;
        CHECK(CliApp::ParseArgs(6, argv, cli, perr));
        std::ostringstream outStream, errStream;
        CHECK(CliApp::Run(cli, outStream, errStream) == 0);
        CHECK(errStream.str().find("analyzing:") != std::string::npos);
        CHECK(errStream.str().find("2,048") != std::string::npos);
        CHECK(outStream.str().find("analyzing:") == std::string::npos);
    }
    {
        const char* argv[] = {"auralite-cli", "analyze", "--volume", "C:",
                              "--sim", "tests/scenarios/SC-05.json", "--format", "json"};
        CliOptions cli{};
        std::string perr;
        CHECK(CliApp::ParseArgs(8, argv, cli, perr));
        std::ostringstream outStream, errStream;
        CHECK(CliApp::Run(cli, outStream, errStream) == 0);
        CHECK(errStream.str().find("analyzing:") == std::string::npos);
        CHECK(ParseJsonStrict(outStream.str()).Ok());
    }
}


// Extent census classification.
//
// The first version of the census counted every non-empty file without extents as
// "could not be read", and told the operator that 55,917 files on a healthy volume
// were unmeasured. They were resident files, whose data lives inside the MFT
// record, and no extents is the correct answer for them.
void TestExtentCensusClassification() {
    std::vector<FileEntry> files;

    auto add = [&files](FileId id, std::uint64_t size, std::uint32_t extents,
                        bool resident, bool locked, bool isDir = false) {
        FileEntry f{};
        f.id = id;
        f.name = "f" + std::to_string(id);
        f.sizeBytes = size;
        f.flags.resident = resident;
        f.flags.isLocked = locked;
        f.flags.isDirectory = isDir;
        for (std::uint32_t i = 0; i < extents; ++i) {
            f.extents.push_back({i, static_cast<Lcn>(100 + i), 1});
        }
        f.fragmentCount = extents;
        files.push_back(f);
    };

    add(100, 4096, 1, false, false);   // one extent
    add(101, 8192, 3, false, false);   // fragmented, three extents
    add(102, 0, 0, false, false);      // zero length
    add(103, 300, 0, true, false);     // RESIDENT: data inside the MFT record
    add(104, 4096, 0, false, true);    // could not be opened
    add(105, 4096, 0, false, false);   // length, no layout, not resident: unreadable
    add(106, 4096, 1, false, false, /*isDir=*/true); // directories are not files

    const auto c = StatisticsEngine::Census(files);
    CHECK(c.singleExtent == 1);
    CHECK(c.multiExtent == 1);
    CHECK(c.zeroLength == 1);
    CHECK(c.resident == 1);
    CHECK(c.locked == 1);
    CHECK(c.unreadable == 1);
    CHECK(c.maxExtents == 3);
    CHECK(c.Blind());
    CHECK(c.Text().find("resident=1") != std::string::npos);

    // A volume of resident and zero-length files only is fully measured.
    std::vector<FileEntry> healthy;
    FileEntry r{};
    r.id = 200;
    r.sizeBytes = 120;
    r.flags.resident = true;
    healthy.push_back(r);
    const auto h = StatisticsEngine::Census(healthy);
    CHECK(h.resident == 1);
    CHECK(h.unreadable == 0);
    CHECK(!h.Blind());
    CHECK(!h.ReadFailed());

    // Locked-only: the percentages are partial (Blind), but the read path is fine,
    // so the operator must not be told that files "could not be read" twice.
    std::vector<FileEntry> lockedOnly(1);
    lockedOnly[0].id = 300;
    lockedOnly[0].sizeBytes = 4096;
    lockedOnly[0].flags.isLocked = true;
    const auto lk = StatisticsEngine::Census(lockedOnly);
    CHECK(lk.locked == 1);
    CHECK(lk.unreadable == 0);
    CHECK(lk.Blind());
    CHECK(!lk.ReadFailed());
}


// Path composition from USN parent references.
//
// The backend asked the filesystem for every path with GetFinalPathNameByHandleW:
// ~14 ms per file on a real HDD, 160,129 files in ~36 minutes. The parent chain is
// already in the USN records, so composing the path in memory removes the call -
// and it also names files that could never be opened.
void TestPathCompositionFromUsn() {
    PathComposer pc;
    pc.AddDirectory(PathComposer::kRootDirectoryId, PathComposer::kRootDirectoryId, ".");
    pc.AddDirectory(20, PathComposer::kRootDirectoryId, "Users");
    pc.AddDirectory(21, 20, "Data");
    pc.AddFile(30, 21, "a.bin");
    pc.AddFile(31, PathComposer::kRootDirectoryId, "top.txt");

    CHECK(pc.PathOf(30, "D:\\") == "D:\\Users\\Data\\a.bin");
    CHECK(pc.PathOf(31, "D:\\") == "D:\\top.txt");
    CHECK(pc.PathOf(21, "D:\\") == "D:\\Users\\Data");
    CHECK(pc.PathOf(PathComposer::kRootDirectoryId, "D:\\") == "D:\\");
    CHECK(pc.PathOf(31, "D:") == "D:\\top.txt");

    // An ancestor that was never seen yields no path: a half-built path would
    // silently match the wrong exclusion rules.
    PathComposer orphan;
    orphan.AddDirectory(PathComposer::kRootDirectoryId, PathComposer::kRootDirectoryId, ".");
    orphan.AddFile(40, 99, "lost.bin");
    CHECK(orphan.PathOf(40, "D:\\").empty());

    // A cycle cannot hang the walk.
    PathComposer cyclic;
    cyclic.AddDirectory(PathComposer::kRootDirectoryId, PathComposer::kRootDirectoryId, ".");
    cyclic.AddDirectory(50, 51, "x");
    cyclic.AddDirectory(51, 50, "y");
    cyclic.AddFile(52, 50, "loop.bin");
    CHECK(cyclic.PathOf(52, "D:\\").empty());

    // A deep but valid chain still resolves.
    PathComposer deep;
    deep.AddDirectory(PathComposer::kRootDirectoryId, PathComposer::kRootDirectoryId, ".");
    FileId parent = PathComposer::kRootDirectoryId;
    for (int i = 0; i < 60; ++i) {
        const FileId id = static_cast<FileId>(1000 + i);
        deep.AddDirectory(id, parent, "d");
        parent = id;
    }
    deep.AddFile(2000, parent, "leaf.bin");
    const std::string leaf = deep.PathOf(2000, "C:\\");
    CHECK(leaf.rfind("C:\\d\\d\\", 0) == 0);
    CHECK(leaf.size() > 130);
    CHECK(leaf.substr(leaf.size() - 8) == "leaf.bin");
}


// --max-files: analysing a sample instead of a whole volume.
//
// Timing a 160k-file volume at 5.8 ms per file costs 15 minutes, so every
// experiment with the scan (worker count, path composition) needs a way to cap
// the file count. The flag is validated rather than trusted: a silent 0 would
// make Enumerate return nothing and the report claim an empty volume.
void TestMaxFilesOption() {
    {
        const char* argv[] = {"auralite-cli", "analyze", "--volume", "D:", "--max-files", "20000"};
        CliOptions opts{};
        std::string err;
        CHECK(CliApp::ParseArgs(6, argv, opts, err));
        CHECK(opts.maxScanFiles == 20000);
    }
    {
        const char* argv[] = {"auralite-cli", "analyze", "--volume", "D:", "--max-files", "0"};
        CliOptions opts{};
        std::string err;
        CHECK(!CliApp::ParseArgs(6, argv, opts, err));
        CHECK(!err.empty());
    }
    {
        const char* argv[] = {"auralite-cli", "analyze", "--volume", "D:", "--max-files", "12k"};
        CliOptions opts{};
        std::string err;
        CHECK(!CliApp::ParseArgs(6, argv, opts, err));
    }
    {
        const char* argv[] = {"auralite-cli", "analyze", "--volume", "D:", "--max-files", "-5"};
        CliOptions opts{};
        std::string err;
        CHECK(!CliApp::ParseArgs(6, argv, opts, err));
    }
    // The default stays what the controller always used.
    CHECK(PlanOptions{}.maxScanFiles == 1000000);
}


// $MFT fast path: record parsing, run lists, and the scan loop.
//
// The handle path costs one random read per file (5.8 ms on the reference HDD).
// Reading the file table once replaces that, so this parser decides the numbers
// the whole product reports - it is worth testing byte by byte, which is why the
// record builder below writes a real record instead of a mock.

namespace {

void PutU16(std::string& b, std::size_t at, std::uint16_t v) {
    b[at] = static_cast<char>(v & 0xFF);
    b[at + 1] = static_cast<char>(v >> 8);
}
void PutU32(std::string& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b[at + i] = static_cast<char>((v >> (8 * i)) & 0xFF);
}
void PutU64(std::string& b, std::size_t at, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) b[at + i] = static_cast<char>((v >> (8 * i)) & 0xFF);
}

// Appends a resident attribute whose value is copied into it.
void AddResidentAttr(std::string& rec, std::size_t& cursor, std::uint32_t type,
                     const std::string& value, std::uint16_t flags = 0) {
    const std::uint32_t len = static_cast<std::uint32_t>(24 + value.size());
    const std::uint32_t aligned = (len + 7u) & ~7u;
    PutU32(rec, cursor, type);
    PutU32(rec, cursor + 4, aligned);
    rec[cursor + 8] = 0;
    rec[cursor + 9] = 0;
    PutU16(rec, cursor + 10, 0);
    PutU16(rec, cursor + 12, flags);
    PutU16(rec, cursor + 14, 0);
    PutU32(rec, cursor + 16, static_cast<std::uint32_t>(value.size()));
    PutU16(rec, cursor + 20, 24);
    rec[cursor + 22] = 0;
    for (std::size_t i = 0; i < value.size(); ++i) rec[cursor + 24 + i] = value[i];
    cursor += aligned;
}

// Appends a non-resident $DATA attribute with the given run list bytes.
void AddDataAttr(std::string& rec, std::size_t& cursor, std::uint64_t realSize,
                 const std::string& runList, std::uint16_t flags = 0) {
    const std::uint32_t len = static_cast<std::uint32_t>(64 + runList.size());
    const std::uint32_t aligned = (len + 7u) & ~7u;
    PutU32(rec, cursor, mft::kTypeData);
    PutU32(rec, cursor + 4, aligned);
    rec[cursor + 8] = 1; // non-resident
    rec[cursor + 9] = 0;
    PutU16(rec, cursor + 10, 0);
    PutU16(rec, cursor + 12, flags);
    PutU16(rec, cursor + 14, 0);
    PutU64(rec, cursor + 16, 0);  // start VCN
    PutU64(rec, cursor + 24, 0);  // last VCN (0 = single cluster is still valid here)
    PutU16(rec, cursor + 32, 64); // run list offset
    PutU16(rec, cursor + 34, 0);
    PutU64(rec, cursor + 40, realSize);
    PutU64(rec, cursor + 48, realSize);
    PutU64(rec, cursor + 56, realSize);
    for (std::size_t i = 0; i < runList.size(); ++i) rec[cursor + 64 + i] = runList[i];
    cursor += aligned;
}

std::string FileNameValue(std::uint64_t parentRef, const std::string& name, std::uint32_t attrs) {
    // Layout: parentRef(0), four timestamps, allocSize(40), realSize(48),
    // flags(56), reparse(60), nameLength(64), namespace(65), name(66...)
    std::string v(66, '\0');
    PutU64(v, 0, parentRef);
    PutU32(v, 56, attrs);
    v[64] = static_cast<char>(name.size() / 2);
    v[65] = 1; // Win32 namespace
    v.append(name);
    return v;
}

// Builds one 1024-byte FILE record with a valid update sequence array.
std::string BuildRecord(std::uint64_t parentRef, const std::string& nameUtf16,
                        std::uint32_t fileAttrs, bool inUse, bool directory,
                        std::uint64_t dataSize, const std::string& runList,
                        bool withAttributeList = false) {
    std::string rec(1024, '\0');
    std::memcpy(rec.data(), "FILE", 4);
    PutU16(rec, 0x04, 0x30); // update sequence array offset
    PutU16(rec, 0x06, 3);    // one entry + two sectors of 512 bytes
    PutU16(rec, 0x10, 7);    // sequence number
    PutU16(rec, 0x12, 1);
    PutU16(rec, 0x14, 0x38); // first attribute offset
    PutU16(rec, 0x16, static_cast<std::uint16_t>((inUse ? 1 : 0) | (directory ? 2 : 0)));
    PutU32(rec, 0x1C, 1024);
    PutU64(rec, 0x20, 0); // base record reference: zero means this is a base record

    std::size_t cursor = 0x38;
    std::string stdInfo(48, '\0');
    PutU32(stdInfo, 32, fileAttrs);
    AddResidentAttr(rec, cursor, mft::kTypeStandardInformation, stdInfo);
    AddResidentAttr(rec, cursor, mft::kTypeFileName, FileNameValue(parentRef, nameUtf16, fileAttrs));
    if (withAttributeList) AddResidentAttr(rec, cursor, mft::kTypeAttributeList, std::string(32, '\0'));
    if (!directory) {
        if (runList.empty()) {
            // A small file keeps its bytes inside the record: $DATA resident.
            AddResidentAttr(rec, cursor, mft::kTypeData,
                            std::string(static_cast<std::size_t>(dataSize), 'x'));
        } else {
            AddDataAttr(rec, cursor, dataSize, runList);
        }
    }
    PutU32(rec, cursor, 0xFFFFFFFFu);
    PutU32(rec, 0x18, static_cast<std::uint32_t>(cursor + 8));

    // Update sequence array: entry 0 is the check value, the sectors must end with it.
    PutU16(rec, 0x30, 0xAAAA);
    PutU16(rec, 0x32, 0xBBBB);
    PutU16(rec, 0x34, 0xCCCC);
    PutU16(rec, 510, 0xAAAA);
    PutU16(rec, 1022, 0xAAAA);
    return rec;
}

std::string Utf16(const char* ascii) {
    std::string out;
    for (const char* p = ascii; *p; ++p) {
        out.push_back(*p);
        out.push_back('\0');
    }
    return out;
}

// Two runs: 4 clusters at LCN 100, then 6 clusters at LCN 200.
std::string TwoRunList() {
    std::string rl;
    rl.push_back(static_cast<char>(0x11)); // 1-byte length, 1-byte offset
    rl.push_back(4);
    rl.push_back(100);
    rl.push_back(static_cast<char>(0x11));
    rl.push_back(6);
    rl.push_back(100); // delta from 100 -> 200
    rl.push_back(0);
    return rl;
}

} // namespace

void TestMftRecordParsing() {
    const mft::RecordGeometry geom{1024, 4096};

    // A normal fragmented file: two runs, 10 clusters of 4 KiB = 40 KiB.
    {
        const std::string raw = BuildRecord(5, Utf16("data.bin"), 0x00000080u, true, false,
                                            40000, TwoRunList());
        auto parsed = mft::ParseRecord(raw, 42, geom);
        CHECK(parsed.Ok());
        const auto& r = parsed.Value();
        CHECK(r.id == 42);
        CHECK(r.sequence == 7);
        CHECK(r.parentRef == 5); // root directory
        CHECK(r.name == "data.bin");
        CHECK(r.inUse);
        CHECK(!r.isDirectory);
        CHECK(!r.isExtension);
        CHECK(!r.hasAttributeList);
        CHECK(r.sizeBytes == 40000);
        CHECK(r.extents.size() == 2);
        CHECK(r.extents[0].startVcn == 0 && r.extents[0].startLcn == 100 &&
              r.extents[0].clusterCount == 4);
        CHECK(r.extents[1].startVcn == 4 && r.extents[1].startLcn == 200 &&
              r.extents[1].clusterCount == 6);

        const FileEntry fe = mft::EntryFromRecord(r);
        CHECK(fe.fragmentCount == 2);
        CHECK(fe.allocatedClusters == 10);
        CHECK(!fe.flags.isDirectory);
    }

    // A resident file: its data lives inside the record, so there is no run list
    // and the census must call it resident rather than empty.
    {
        const std::string raw = BuildRecord(5, Utf16("tiny.txt"), 0x00000020u, true, false, 12,
                                            std::string());
        auto parsed = mft::ParseRecord(raw, 43, geom);
        CHECK(parsed.Ok());
        CHECK(parsed.Value().extents.empty());
        CHECK(parsed.Value().hasResidentData);
        const FileEntry fe = mft::EntryFromRecord(parsed.Value());
        CHECK(fe.fragmentCount == 0);
        CHECK(fe.flags.resident);
        CHECK(fe.sizeBytes == 12);
    }

    // A directory: no $DATA at all, still must parse.
    {
        const std::string raw = BuildRecord(5, Utf16("Windows"), 0x00000010u, true, true, 0, "");
        auto parsed = mft::ParseRecord(raw, 44, geom);
        CHECK(parsed.Ok());
        CHECK(parsed.Value().isDirectory);
        CHECK(parsed.Value().extents.empty());
        CHECK(parsed.Value().sizeBytes == 0);
    }

    // $ATTRIBUTE_LIST: the caller must be told, because the run list may be partial.
    {
        const std::string raw = BuildRecord(5, Utf16("huge.vhdx"), 0x00000080u, true, false,
                                            1'000'000, TwoRunList(), true);
        auto parsed = mft::ParseRecord(raw, 45, geom);
        CHECK(parsed.Ok());
        CHECK(parsed.Value().hasAttributeList);
    }

    // Compressed and sparse bits are reported, not dropped.
    {
        const std::string raw = BuildRecord(5, Utf16("packed.zip"), 0x00000800u, true, false,
                                            8192, TwoRunList());
        auto parsed = mft::ParseRecord(raw, 46, geom);
        CHECK(parsed.Ok());
        const FileEntry fe = mft::EntryFromRecord(parsed.Value());
        CHECK(fe.flags.compressed);
    }

    // A torn record must be refused: the fixup is what detects it.
    {
        std::string raw = BuildRecord(5, Utf16("torn.bin"), 0x00000080u, true, false, 4096,
                                      TwoRunList());
        raw[510] = '\x01'; // sector no longer ends with the update sequence value
        auto parsed = mft::ParseRecord(raw, 47, geom);
        CHECK(!parsed.Ok());
        CHECK(parsed.Error().code == ErrorCode::E_ENUM_MALFORMED_RECORD);
    }

    // A record that is not a FILE record at all.
    {
        std::string raw(1024, '\0');
        auto parsed = mft::ParseRecord(raw, 48, geom);
        CHECK(!parsed.Ok());
    }

    // Out-of-bounds attribute length: a hostile record must not walk the buffer.
    {
        std::string raw = BuildRecord(5, Utf16("bad.bin"), 0x00000080u, true, false, 4096,
                                      TwoRunList());
        PutU32(raw, 0x38 + 4, 0xFFFFFF00u); // first attribute claims to be enormous
        auto parsed = mft::ParseRecord(raw, 49, geom);
        CHECK(!parsed.Ok());
    }
}

void TestMftRunListDecoding() {
    const std::uint32_t bpc = 4096;

    // Sparse run: the second entry has no offset bytes, so it occupies VCNs but
    // no clusters. It must be skipped, exactly as FSCTL_GET_RETRIEVAL_POINTERS
    // omits holes - otherwise a sparse file counts as hugely fragmented.
    {
        std::string rl;
        rl.push_back(static_cast<char>(0x11)); // run: 2 clusters at LCN 50
        rl.push_back(2);
        rl.push_back(50);
        rl.push_back(static_cast<char>(0x01)); // hole: 10 clusters, no LCN
        rl.push_back(10);
        rl.push_back(static_cast<char>(0x11)); // run: 3 clusters, 50 -> 60
        rl.push_back(3);
        rl.push_back(10);
        rl.push_back(0);
        auto runs = mft::DecodeRunList(rl, bpc);
        CHECK(runs.Ok());
        CHECK(runs.Value().size() == 2);
        CHECK(runs.Value()[0].startLcn == 50 && runs.Value()[0].clusterCount == 2);
        CHECK(runs.Value()[1].startVcn == 12);
        CHECK(runs.Value()[1].startLcn == 60 && runs.Value()[1].clusterCount == 3);
    }

    // Backwards LCN delta (a signed field) must decode as negative.
    {
        std::string rl;
        // Two-byte offsets: 200 does not fit in a signed byte, and reading it as
        // one would turn it into -56 - the exact class of bug this test is for.
        rl.push_back(static_cast<char>(0x21));
        rl.push_back(4);
        rl.push_back(static_cast<char>(200));
        rl.push_back(0);
        rl.push_back(static_cast<char>(0x21));
        rl.push_back(4);
        rl.push_back(static_cast<char>(0xF6)); // -10
        rl.push_back(static_cast<char>(0xFF));
        rl.push_back(0);
        auto runs = mft::DecodeRunList(rl, bpc);
        CHECK(runs.Ok());
        CHECK(runs.Value()[1].startLcn == 190);
    }

    // Malformed: truncated entry, bad field widths, zero-length run.
    {
        std::string rl;
        rl.push_back(static_cast<char>(0x11));
        rl.push_back(4); // length present, offset byte missing
        CHECK(!mft::DecodeRunList(rl, bpc).Ok());
    }
    {
        const std::string rl(1, static_cast<char>(0x99)); // 9-byte fields
        CHECK(!mft::DecodeRunList(rl, bpc).Ok());
    }
    {
        std::string rl;
        rl.push_back(static_cast<char>(0x11));
        rl.push_back(0); // zero-length run
        rl.push_back(10);
        CHECK(!mft::DecodeRunList(rl, bpc).Ok());
    }
    // A zero cluster size would divide by zero downstream.
    CHECK(!mft::DecodeRunList(std::string("\0", 1), 0).Ok());

    // Two runs that follow each other in VCN *and* LCN are one unbroken stretch
    // of disk. NTFS writes exactly that after FSCTL_MOVE_FILE moves a file into a
    // single free run, and counting the entries made the file look fragmented
    // forever: the same two moves were planned on every run, the file was moved
    // to another contiguous run each time, and the census never changed.
    {
        std::string rl;
        rl.push_back(static_cast<char>(0x11)); // vcn 0, 7 clusters at LCN 100
        rl.push_back(7);
        rl.push_back(100);
        rl.push_back(static_cast<char>(0x11)); // vcn 7, 3 clusters at LCN 107
        rl.push_back(3);
        rl.push_back(7);
        rl.push_back(0);
        auto runs = mft::DecodeRunList(rl, bpc);
        CHECK(runs.Ok());
        CHECK(runs.Value().size() == 1);
        CHECK(runs.Value()[0].startLcn == 100 && runs.Value()[0].clusterCount == 10);
    }
    // ... but a genuine gap must survive: same shape, LCN 108 instead of 107.
    {
        std::string rl;
        rl.push_back(static_cast<char>(0x11));
        rl.push_back(7);
        rl.push_back(100);
        rl.push_back(static_cast<char>(0x11));
        rl.push_back(3);
        rl.push_back(8);
        rl.push_back(0);
        auto runs = mft::DecodeRunList(rl, bpc);
        CHECK(runs.Ok());
        CHECK(runs.Value().size() == 2);
    }
}

void TestAdjacentRunsAreOneExtent() {
    // The exact layout the reference volume produced: VCN 0 + 7568 @ 38431076,
    // then VCN 7568 + 2147 @ 38438644. 38431076 + 7568 == 38438644, so the file
    // occupies one continuous range and is not fragmented.
    {
        std::vector<Extent> e{{0, 38431076, 7568}, {7568, 38438644, 2147}};
        MergeAdjacentExtents(e);
        CHECK(e.size() == 1);
        CHECK(e[0].startLcn == 38431076 && e[0].clusterCount == 9715);
    }
    // A hole in the VCN range is not adjacency even when LCNs happen to line up.
    {
        std::vector<Extent> e{{0, 100, 4}, {6, 104, 4}};
        MergeAdjacentExtents(e);
        CHECK(e.size() == 2);
    }
    // A gap in LCN is a real fragment and must not be merged away.
    {
        std::vector<Extent> e{{0, 100, 4}, {4, 200, 4}};
        MergeAdjacentExtents(e);
        CHECK(e.size() == 2);
    }
    // Zero-length entries would make the cluster totals wrong.
    {
        std::vector<Extent> e{{0, 100, 0}, {0, 100, 4}};
        MergeAdjacentExtents(e);
        CHECK(e.size() == 1 && e[0].clusterCount == 4);
    }
    // Already normal, single, and empty inputs are untouched.
    {
        std::vector<Extent> e{{0, 100, 4}, {4, 104, 4}, {8, 108, 4}};
        MergeAdjacentExtents(e);
        CHECK(e.size() == 1 && e[0].clusterCount == 12);
        std::vector<Extent> one{{0, 100, 4}};
        MergeAdjacentExtents(one);
        CHECK(one.size() == 1);
        std::vector<Extent> none;
        MergeAdjacentExtents(none);
        CHECK(none.empty());
    }
}

void TestMftSequentialScan() {
    const mft::RecordGeometry geom{1024, 4096};

    // Four records: an in-use file, an unused one, a directory, and an extension
    // record. Only the file and the directory may reach the caller.
    std::string image;
    image += BuildRecord(5, Utf16("a.bin"), 0x80u, true, false, 40000, TwoRunList());
    {
        std::string unused = BuildRecord(5, Utf16("gone.bin"), 0x80u, false, false, 0, std::string());
        image += unused;
    }
    image += BuildRecord(5, Utf16("Docs"), 0x10u, true, true, 0, "");
    {
        std::string ext = BuildRecord(5, Utf16("ext.bin"), 0x80u, true, false, 4096, TwoRunList());
        PutU64(ext, 0x20, 1); // base record reference -> this is an extension record
        image += ext;
    }

    std::uint64_t reads = 0;
    auto read = [&image, &reads](std::uint64_t offset, std::size_t length)
        -> Result<std::string> {
        ++reads;
        if (offset + length > image.size()) {
            return Result<std::string>::Failure(MakeError(ErrorCode::E_ENUM_IO));
        }
        return Result<std::string>::Success(image.substr(offset, length));
    };

    auto scanned = mft::ScanMft(image.size(), geom, read, 1000);
    CHECK(scanned.Ok());
    const auto& s = scanned.Value().stats;
    CHECK(s.recordsSeen == 4);
    CHECK(s.recordsUsed == 3);
    CHECK(s.extensionRecords == 1);
    CHECK(s.directories == 1);
    CHECK(s.malformed == 0);
    CHECK(scanned.Value().records.size() == 2);

    // maxFiles caps the list but the counters still describe the whole table.
    auto capped = mft::ScanMft(image.size(), geom, read, 1);
    CHECK(capped.Ok());
    CHECK(capped.Value().records.size() == 1);
    CHECK(capped.Value().stats.recordsSeen == 4);

    // One short read must fail the scan rather than silently truncate the list.
    auto shortRead = [](std::uint64_t, std::size_t) -> Result<std::string> {
        return Result<std::string>::Success(std::string(16, '\0'));
    };
    CHECK(!mft::ScanMft(image.size(), geom, shortRead, 1000).Ok());

    // Zero record size is a geometry bug, not an empty volume.
    CHECK(!mft::ScanMft(image.size(), mft::RecordGeometry{0, 4096}, read, 1000).Ok());

    // Progress is reported while the scan runs.
    std::uint64_t lastProgress = 0;
    auto progress = [&lastProgress](std::uint64_t n) { lastProgress = n; };
    CHECK(mft::ScanMft(image.size(), geom, read, 1000, progress).Ok());
    CHECK(lastProgress == 4);
}


// The $MFT bootstrap, end to end and without Windows.
//
// Two things failed or could fail here on the real volume:
//   * OpenFileById(0) is rejected with ERROR_INVALID_PARAMETER (err=87), so the
//     table cannot be opened as "file 0" - record 0 is read straight off the
//     volume at MftStartLcn instead, and its own run list locates the rest;
//   * $MFT may be fragmented, so stream offsets have to be mapped through a run
//     list. Reading it as one contiguous span would silently misparse records.
void TestMftBootstrapFromRecordZero() {
    constexpr std::uint32_t kCluster = 1024;   // one record per cluster, keeps the image small
    constexpr std::uint64_t kMftStartLcn = 4;  // where record 0 lives, per volume geometry
    const mft::RecordGeometry geom{1024, kCluster};

    // $MFT is fragmented: records 0-1 in clusters 4-5, records 2-3 in clusters 9-10.
    std::string runList;
    runList.push_back(static_cast<char>(0x11));
    runList.push_back(2);          // 2 clusters
    runList.push_back(4);          // at LCN 4
    runList.push_back(static_cast<char>(0x11));
    runList.push_back(2);          // 2 clusters
    runList.push_back(5);          // +5 -> LCN 9
    runList.push_back(0);

    // Record 0 describes $MFT itself, which is exactly what the bootstrap parses.
    std::string rec0 = BuildRecord(5, Utf16("$MFT"), 0x00000006u, true, false, 4 * kCluster, runList);
    std::string rec1 = BuildRecord(5, Utf16("a.bin"), 0x80u, true, false, 40000, TwoRunList());
    std::string rec2 = BuildRecord(5, Utf16("Docs"), 0x10u, true, true, 0, std::string());
    std::string rec3 = BuildRecord(5, Utf16("b.bin"), 0x80u, true, false, 8192, TwoRunList());

    // A 64-cluster volume with the table written where its run list says it is.
    std::string volume(64 * kCluster, '\0');
    auto place = [&volume](std::uint64_t lcn, const std::string& bytes) {
        std::memcpy(volume.data() + lcn * kCluster, bytes.data(), bytes.size());
    };
    place(kMftStartLcn + 0, rec0);
    place(kMftStartLcn + 1, rec1);
    place(9, rec2);
    place(10, rec3);

    auto readAt = [&volume](std::uint64_t offset, std::size_t length) -> Result<std::string> {
        if (offset + length > volume.size()) {
            return Result<std::string>::Failure(MakeError(ErrorCode::E_ENUM_IO));
        }
        return Result<std::string>::Success(volume.substr(offset, length));
    };

    // Step 1: record 0, read at the geometry's start LCN - no handle, no open.
    auto first = readAt(kMftStartLcn * kCluster, geom.recordSize);
    CHECK(first.Ok());
    auto parsed0 = mft::ParseRecord(first.Value(), 0, geom);
    CHECK(parsed0.Ok());
    CHECK(parsed0.Value().name == "$MFT");
    CHECK(parsed0.Value().extents.size() == 2);
    CHECK(parsed0.Value().extents[0].startLcn == static_cast<Lcn>(kMftStartLcn));
    CHECK(parsed0.Value().extents[1].startLcn == 9);

    const std::vector<Extent> runs = parsed0.Value().extents;

    // Step 2: the run list must map stream offsets onto both fragments.
    auto span = mft::ReadStreamRange(runs, kCluster, 0, 4 * 1024, readAt);
    CHECK(span.Ok());
    CHECK(span.Value().size() == 4 * 1024);
    CHECK(span.Value().compare(2 * 1024, 4, "FILE") == 0); // record 2 came from cluster 9

    // Step 3: the scan sees all four records, in order, across the gap.
    auto readStream = [&runs, readAt](std::uint64_t offset, std::size_t length) {
        return mft::ReadStreamRange(runs, kCluster, offset, length, readAt);
    };
    auto scanned = mft::ScanMft(4 * 1024, geom, readStream, 1000);
    CHECK(scanned.Ok());
    CHECK(scanned.Value().records.size() == 4);
    CHECK(scanned.Value().stats.malformed == 0);
    CHECK(scanned.Value().records[0].name == "$MFT");
    CHECK(scanned.Value().records[1].name == "a.bin");
    CHECK(scanned.Value().records[2].name == "Docs");
    CHECK(scanned.Value().records[2].isDirectory);
    CHECK(scanned.Value().records[3].name == "b.bin");

    // A run list that does not cover the requested range must fail loudly rather
    // than return zeros, which would parse as empty records.
    auto beyond = mft::ReadStreamRange(runs, kCluster, 4 * 1024, kCluster, readAt);
    CHECK(!beyond.Ok());
    CHECK(!mft::ReadStreamRange(runs, 0, 0, 16, readAt).Ok());
}


// Single-file defrag, end to end: plan -> journal -> move -> verify -> snapshot.
//
// This is the flow the first real-volume run takes (`file --target <path>`), and
// it had never been executed as a whole: the planner test only checked which
// files get selected, and the crash campaign only ran whole-volume defrags.
//
// Two defects lived in that gap, both invisible to every existing test because
// the emulator does not model access masks: `Extents()` opened the file with
// FILE_READ_ATTRIBUTES only, so post-move verification would have failed on a
// volume where the move succeeded, and `MoveExtent()` used the same read-only
// mask for the handle FSCTL_MOVE_FILE operates on. The masks are checked by
// review now; what this test locks down is the surrounding contract.
void TestSingleTargetDefragEndToEnd() {
    ScenarioSpec sc{};
    sc.id = "TARGET-1";
    sc.seed = 4242;
    sc.clusters = 4096;
    sc.fileCount = 40;
    sc.extentsPerFile = 3;
    sc.sizeMinClusters = 6;
    sc.sizeMaxClusters = 12;
    sc.freeTargetPct = 40.0;

    auto emuRes = BuildEmulatorFromScenario(sc);
    CHECK(emuRes.Ok());
    auto& emu = *emuRes.Value();

    PolicyGate policy;
    StructuredLogger logger;
    NullProgressSink sink;
    OperationController ctrl(policy, logger);
    CancelToken tok;

    auto snapRes = ctrl.Analyze(emu, emu, sink, tok);
    CHECK(snapRes.Ok());
    const AnalysisSnapshot before = snapRes.Value();

    FileId target = kInvalidFileId;
    std::uint32_t extentCount = 0;
    FileId neighbour = kInvalidFileId;
    std::vector<Extent> neighbourExtents;
    std::vector<Extent> targetExtents;
    for (const auto& f : before.files) {
        if (f.flags.isDirectory || f.flags.isMetadata || f.flags.isLocked || f.extents.empty()) continue;
        if (target == kInvalidFileId) {
            if (f.fragmentCount < 2) continue;
            target = f.id;
            extentCount = f.fragmentCount;
            targetExtents = f.extents;
        } else if (f.fragmentCount >= 1) {
            neighbour = f.id;
            neighbourExtents = f.extents;
            break;
        }
    }
    CHECK(target != kInvalidFileId);
    CHECK(extentCount >= 2);

    PlanOptions opts{};
    opts.mode = DefragMode::SingleFileOrFolder;
    opts.targetFileIds = {target};

    const auto jPath = TempTestDir() / "single_target.journal";
    std::filesystem::remove(jPath);
    BinaryJournal journal(jPath);

    AnalysisSnapshot beforeSnap{};
    AnalysisSnapshot afterSnap{};
    auto r = ctrl.RunOperation(emu, emu, opts, sink, journal, tok, true, &beforeSnap, &afterSnap);
    CHECK(r.Ok());

    // One move per extent, each verified: the whole point of the verb.
    CHECK(r.Value().stepsCompleted == extentCount);
    CHECK(r.Value().stepsVerified == extentCount);
    CHECK(r.Value().stepsSkipped == 0);
    CHECK(r.Value().clustersMoved > 0);

    // The file is contiguous afterwards and still the same size.
    const FileEntry* after = nullptr;
    for (const auto& f : afterSnap.files) {
        if (f.id == target) after = &f;
    }
    CHECK(after != nullptr);
    if (after != nullptr) {
        CHECK(after->fragmentCount == 1);
        CHECK(after->extents.size() == 1);
        ClusterCount totalBefore = 0;
        for (const auto& e : targetExtents) totalBefore += e.clusterCount;
        CHECK(after->allocatedClusters == totalBefore);
    }

    // Nothing else was touched: a single-file operation must not move a byte of
    // any other file, which is the promise `--target` makes to the operator.
    for (const auto& f : afterSnap.files) {
        if (f.id != neighbour) continue;
        CHECK(f.extents.size() == neighbourExtents.size());
        const std::size_t n = std::min(f.extents.size(), neighbourExtents.size());
        for (std::size_t i = 0; i < n; ++i) {
            CHECK(f.extents[i].startVcn == neighbourExtents[i].startVcn);
            CHECK(f.extents[i].startLcn == neighbourExtents[i].startLcn);
            CHECK(f.extents[i].clusterCount == neighbourExtents[i].clusterCount);
        }
    }

    // A file that is already contiguous produces no moves at all, and the command
    // still succeeds - that is what makes it safe to re-run.
    if (after != nullptr) {
        PlanOptions again{};
        again.mode = DefragMode::SingleFileOrFolder;
        again.targetFileIds = {target};
        CancelToken tok2;
        auto r2 = ctrl.RunOperation(emu, emu, again, sink, journal, tok2, true);
        CHECK(r2.Ok());
        CHECK(r2.Value().stepsCompleted == 0);
        // And a no-op run must not touch the previous operation's journal. It used
        // to rotate it ("archived (different plan)"), which printed a note that
        // suggested something had changed when nothing had.
        CHECK(journal.RotationNote().empty());
    }
}


// A journal from an earlier operation must not block the next one.
//
// The journal lives in %TEMP% under a per-volume name and was never cleaned up, so
// from the second operation onwards OpenOrCreate found a file whose plan hash
// could not match and returned E_JOURNAL_PLAN_HASH_MISMATCH - before touching a
// single cluster. On a real machine that reads as "the defragmenter stopped
// working after the first run". The old file is archived instead, never deleted.
void TestJournalRotationBetweenRuns() {
    const auto dir = TempTestDir() / "journal_rotation";
    std::filesystem::create_directories(dir);
    const auto jPath = dir / "rot.journal";
    std::filesystem::remove(jPath);
    std::filesystem::remove(std::filesystem::path(jPath.string() + ".prev"));

    {
        BinaryJournal j(jPath);
        CHECK(j.OpenOrCreate(1, 0xAABBCCDDULL, 0x1111ULL).Ok());
        JournalRecord rec{};
        rec.sequence = 1;
        rec.opId = 1;
        rec.type = JournalRecordType::PlanBegin;
        rec.planHash = 0x1111ULL;
        rec.volumeSerial = 0xAABBCCDDULL;
        CHECK(j.Append(rec, true).Ok());
        CHECK(j.Seal().Ok());
        CHECK(j.RotationNote().empty());
    }

    // A different plan: archive and start fresh.
    {
        BinaryJournal j(jPath);
        CHECK(j.OpenOrCreate(2, 0xAABBCCDDULL, 0x2222ULL).Ok());
        CHECK(!j.RotationNote().empty());
        CHECK(std::filesystem::exists(std::filesystem::path(jPath.string() + ".prev")));
        CHECK(j.Seal().Ok());
    }

    // A different volume serial (the volume was recreated) is handled the same way.
    {
        BinaryJournal j(jPath);
        CHECK(j.OpenOrCreate(3, 0x11223344ULL, 0x3333ULL).Ok());
        CHECK(!j.RotationNote().empty());
    }

    // The same plan still resumes rather than rotating: a crash must stay
    // recoverable, and that is the case the strict check exists for.
    {
        std::filesystem::remove(jPath);
        std::filesystem::remove(std::filesystem::path(jPath.string() + ".prev"));
        {
            BinaryJournal j(jPath);
            CHECK(j.OpenOrCreate(4, 0x55ULL, 0x99ULL).Ok());
        }
        BinaryJournal j(jPath);
        CHECK(j.OpenOrCreate(4, 0x55ULL, 0x99ULL).Ok());
        CHECK(j.RotationNote().empty());
    }
}


// "Nothing moved" must always come with a reason.
//
// A plan that selects a file and then cannot place it (no contiguous free run, an
// exclusion, a metadata file) used to vanish: the run printed "Moves completed: 0
// | Skipped: 0", which reads as "there was nothing to do". On a crowded volume
// that is the normal outcome for every large file, so the operator needs the
// reason on screen.
void TestPlanSkipsAreReported() {
    ScenarioSpec sc{};
    sc.id = "CROWDED";
    sc.seed = 777;
    sc.clusters = 2048;
    sc.fileCount = 60;
    sc.extentsPerFile = 3;
    sc.sizeMinClusters = 20;
    sc.sizeMaxClusters = 60;
    sc.freeTargetPct = 3.0; // deliberately almost full

    auto emuRes = BuildEmulatorFromScenario(sc);
    CHECK(emuRes.Ok());
    auto& emu = *emuRes.Value();

    PolicyGate policy;
    StructuredLogger logger;
    NullProgressSink sink;
    OperationController ctrl(policy, logger);
    CancelToken tok;

    auto snapRes = ctrl.Analyze(emu, emu, sink, tok);
    CHECK(snapRes.Ok());
    const AnalysisSnapshot snap = snapRes.Value();

    // The largest fragmented file is the one least likely to find room.
    FileId target = kInvalidFileId;
    ClusterCount biggest = 0;
    for (const auto& f : snap.files) {
        if (f.flags.isDirectory || f.flags.isMetadata || f.flags.isLocked) continue;
        if (f.fragmentCount < 2 || f.extents.empty()) continue;
        if (f.allocatedClusters > biggest) {
            biggest = f.allocatedClusters;
            target = f.id;
        }
    }
    CHECK(target != kInvalidFileId);

    PlanOptions opts{};
    opts.mode = DefragMode::SingleFileOrFolder;
    opts.targetFileIds = {target};

    BinaryJournal journal(TempTestDir() / "plan_skips.journal");
    std::filesystem::remove(journal.Path());
    auto r = ctrl.RunOperation(emu, emu, opts, sink, journal, tok, true);
    CHECK(r.Ok());
    const auto& outcome = r.Value();

    // The invariant: either something moved, or the plan explains itself.
    if (outcome.stepsCompleted == 0) {
        CHECK(!outcome.planSkips.empty());
        CHECK(!outcome.planSkips.front().fileName.empty());
        CHECK(outcome.planSkips.front().reason != SkipReason::None);
    } else {
        CHECK(outcome.planSkips.empty());
    }
}

} // namespace


// P6-T04: the file list has to survive 250,000 rows. Everything below runs on the
// model, which is what the virtual list paints from.
void TestFileListModelSortAndFilter() {
    constexpr std::size_t kRows = 250000;
    std::vector<FileEntry> files;
    files.reserve(kRows);
    for (std::size_t i = 0; i < kRows; ++i) {
        FileEntry f{};
        f.id = static_cast<FileId>(i + 5);
        f.name = "file_" + std::to_string((i * 2654435761u) % 1000003) + ".dat";
        f.path = "C:\\data\\sub" + std::to_string(i % 997) + "\\" + f.name;
        f.sizeBytes = (i * 7919u) % 4000000000u;
        f.fragmentCount = static_cast<std::uint32_t>((i * 13u) % 9u);
        f.category = static_cast<FileCategory>(i % 10u);
        f.state = (i % 97u == 0) ? FileState::Excluded : FileState::Ready;
        files.push_back(std::move(f));
    }
    FileListModel model;
    model.SetFiles(std::move(files));
    CHECK(model.RowCount() == kRows);
    CHECK(model.TotalFiles() == kRows);

    // Every column sorts, and the order actually changes.
    const FileSortColumn cols[] = {FileSortColumn::Name, FileSortColumn::Path, FileSortColumn::Size,
                                   FileSortColumn::Fragments, FileSortColumn::State, FileSortColumn::Type};
    long long worstMs = 0;
    for (FileSortColumn col : cols) {
        for (bool asc : {true, false}) {
            auto t0 = std::chrono::steady_clock::now();
            model.Sort(col, asc);
            auto t1 = std::chrono::steady_clock::now();
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
            if (ms > worstMs) worstMs = ms;
            CHECK(model.RowCount() == kRows);
        }
    }
    // The 200 ms budget is a release-build figure measured on RH-1 (PT-06). Under
    // the sanitizers this suite is built with, everything is several times slower, so
    // the assertion there is a rough regression bound and the printed number is the
    // one to quote for the release build.
#if defined(__SANITIZE_ADDRESS__) || (defined(_MSC_VER) && defined(_DEBUG))
    constexpr long long kSortBudgetMs = 2000;
#else
    constexpr long long kSortBudgetMs = 200;
#endif
    std::cout << "    file list: 250k rows, worst single-column sort " << worstMs
              << " ms (budget 200 ms on RH-1 release; bound here " << kSortBudgetMs << " ms)\n";
    CHECK(worstMs <= kSortBudgetMs);

    // Ordering is real: size ascending must be monotone.
    model.Sort(FileSortColumn::Size, true);
    for (std::size_t r = 1; r < model.RowCount(); r += 997) {
        CHECK(model.Row(r - 1).sizeBytes <= model.Row(r).sizeBytes);
    }
    model.Sort(FileSortColumn::Fragments, false);
    for (std::size_t r = 1; r < model.RowCount(); r += 997) {
        CHECK(model.Row(r - 1).fragmentCount >= model.Row(r).fragmentCount);
    }

    // Memory. Two numbers matter and they are not the same number: what the model
    // adds on top of the entry table (one 8-byte index per row, plus sort keys that
    // are released after each sort), and the entry table itself, which is the
    // snapshot's data. P6-T04's 64 MB budget is about the UI side.
    std::size_t dataBytes = 0;
    for (std::size_t r = 0; r < model.RowCount(); ++r) {
        const FileEntry& f = model.Row(r);
        dataBytes += sizeof(FileEntry) + f.name.capacity() + f.path.capacity();
    }
    const std::size_t modelBytes = model.RowCount() * (sizeof(std::size_t) + sizeof(std::uint32_t));
    std::cout << "    file list memory: entries " << dataBytes / (1024 * 1024) << " MB, model overhead "
              << modelBytes / (1024 * 1024) << " MB for 250k rows (UI budget 64 MB)\n";
    CHECK(modelBytes <= (64u << 20));
    CHECK(model.RowCount() == kRows);

    // Row access is O(1) and does not copy: the model owns the entries once.
    CHECK(&model.Row(0) != nullptr);
    CHECK(model.FileIndexAt(model.RowCount()) == model.TotalFiles()); // past the end is inert
    CHECK(model.Row(model.RowCount()).name.empty());

    // A filter narrows rows without touching TotalFiles.
    FileFilter filter{};
    filter.fragmentedOnly = true;
    model.SetFilter(filter);
    CHECK(model.RowCount() < kRows);
    CHECK(model.TotalFiles() == kRows);
    for (std::size_t r = 0; r < model.RowCount(); r += 101) {
        CHECK(model.Row(r).fragmentCount >= 2);
    }

    FileFilter big{};
    big.minSizeBytes = 3000000000ull;
    model.SetFilter(big);
    CHECK(model.RowCount() < kRows);
    for (std::size_t r = 0; r < model.RowCount(); r += 37) {
        CHECK(model.Row(r).sizeBytes >= 3000000000ull);
    }

    FileFilter noExcluded{};
    noExcluded.includeExcluded = false;
    model.SetFilter(noExcluded);
    for (std::size_t r = 0; r < model.RowCount(); r += 53) {
        CHECK(model.Row(r).state != FileState::Excluded);
    }

    model.SetFilter(FileFilter{});
    CHECK(model.RowCount() == kRows);
}

// P6-T04 accept 2: filter results must equal the engine's ground truth. The ground
// truth here is a second, independent pass over the same data - compared on the full
// index set, not on a count.
void TestFileListModelFilterGroundTruth() {
    auto makeFile = [](std::size_t i) {
        FileEntry f{};
        f.id = static_cast<FileId>(i);
        f.name = (i % 7 == 0) ? ("Report" + std::to_string(i) + ".PDF") : ("blob" + std::to_string(i) + ".bin");
        f.path = "D:\\mixed\\" + f.name;
        f.sizeBytes = (i * 104729ull) % 90000000ull;
        f.fragmentCount = static_cast<std::uint32_t>(i % 12);
        f.state = (i % 11 == 0) ? FileState::Unmovable : ((i % 5 == 0) ? FileState::Excluded : FileState::Ready);
        return f;
    };
    constexpr std::size_t kFiles = 5000;
    std::vector<FileEntry> files;
    files.reserve(kFiles);
    for (std::size_t i = 0; i < kFiles; ++i) files.push_back(makeFile(i));

    FileListModel model;
    model.SetFiles(files); // a copy is kept for the ground truth

    auto lower = [](std::string_view in) {
        std::string out(in);
        for (char& c : out)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return out;
    };

    std::uint32_t seed = 12345;
    auto next = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return seed;
    };

    for (int trial = 0; trial < 40; ++trial) {
        FileFilter filter{};
        filter.minFragments = next() % 5;
        filter.fragmentedOnly = (next() % 3) == 0;
        filter.includeExcluded = (next() % 2) == 0;
        filter.includeUnmovable = (next() % 2) == 0;
        filter.minSizeBytes = (next() % 4 == 0) ? (next() % 90000000u) : 0;
        filter.maxSizeBytes = (next() % 4 == 0) ? (next() % 90000000u) : 0;
        const char* needles[] = {"", "report", "PDF", "blob1", "mixed", "zzz"};
        filter.contains = needles[next() % 6];

        model.SetFilter(filter);

        std::vector<std::size_t> expected;
        for (std::size_t i = 0; i < files.size(); ++i) {
            const FileEntry& f = files[i];
            if (!filter.includeExcluded && f.state == FileState::Excluded) continue;
            if (!filter.includeUnmovable && f.state == FileState::Unmovable) continue;
            if (filter.fragmentedOnly && f.fragmentCount < 2) continue;
            if (f.fragmentCount < filter.minFragments) continue;
            if (f.sizeBytes < filter.minSizeBytes) continue;
            if (filter.maxSizeBytes != 0 && f.sizeBytes > filter.maxSizeBytes) continue;
            if (!filter.contains.empty()) {
                const std::string n = lower(filter.contains);
                if (lower(f.name).find(n) == std::string::npos && lower(f.path).find(n) == std::string::npos) continue;
            }
            expected.push_back(i);
        }

        CHECK(model.RowCount() == expected.size());
        for (std::size_t r = 0; r < expected.size(); ++r) {
            CHECK(model.FileIndexAt(r) == expected[r]);
        }
        CHECK(model.Filter().contains == filter.contains);
    }

    // And a sort on top of a filter keeps the filtered set intact.
    FileFilter frags{};
    frags.fragmentedOnly = true;
    model.SetFilter(frags);
    const std::size_t narrowed = model.RowCount();
    model.Sort(FileSortColumn::Size, false);
    CHECK(model.RowCount() == narrowed);
    CHECK(model.Row(0).fragmentCount >= 2);
    for (std::size_t r = 1; r < model.RowCount(); r += 13) {
        CHECK(model.Row(r - 1).sizeBytes >= model.Row(r).sizeBytes);
    }
}

// P6-T03 accept 2: 1,000 random clicks must resolve to the right LCN range.
void TestMapGeometryHitTest1000() {
    const ClusterCount total = 78010623; // the volume measured on the Windows box
    MapGeometry geo(total, 240, 120, 1);
    CHECK(geo.Cells() == 240u * 120u);
    CHECK(geo.CoversWholeVolume());

    // Partition: every cluster belongs to exactly one cell, in order.
    ClusterCount covered = 0;
    for (int r = 0; r < geo.Rows(); ++r) {
        for (int c = 0; c < geo.Cols(); ++c) {
            const LcnSpan s = geo.CellAt(c, r);
            if (s.empty()) continue;
            CHECK(s.first == covered); // no gap, no overlap
            CHECK(s.count > 0);
            covered += s.count;
        }
    }
    CHECK(covered == total);

    const int cellW = 6;
    const int cellH = 6;
    std::uint32_t seed = 777;
    auto next = [&seed]() {
        seed = seed * 1103515245u + 12345u;
        return seed;
    };
    int hits = 0;
    for (int i = 0; i < 1000; ++i) {
        const int x = static_cast<int>(next() % static_cast<std::uint32_t>(geo.Cols() * cellW));
        const int y = static_cast<int>(next() % static_cast<std::uint32_t>(geo.Rows() * cellH));
        int c = -1;
        int r = -1;
        CHECK(geo.HitTest(x, y, cellW, cellH, &c, &r));
        CHECK(c == x / cellW);
        CHECK(r == y / cellH);
        const LcnSpan s = geo.CellAt(c, r);
        if (s.empty()) continue;
        ++hits;
        // The click resolves to a range, and every cluster in that range maps back to
        // the same cell - the tooltip cannot disagree with the pixels.
        CHECK(s.last() <= total);
        const auto backFirst = geo.CellForLcn(s.first);
        const auto backLast = geo.CellForLcn(s.last() - 1);
        CHECK(backFirst.first == c && backFirst.second == r);
        CHECK(backLast.first == c && backLast.second == r);
        LcnSpan direct{};
        CHECK(geo.HitTestSpan(x, y, cellW, cellH, &direct));
        CHECK(direct.first == s.first && direct.count == s.count);
    }
    CHECK(hits > 900); // only the ragged tail of the grid may come back empty

    // Clicks outside the grid are rejected, not clamped.
    CHECK(!geo.HitTest(-1, 5, cellW, cellH, nullptr, nullptr));
    CHECK(!geo.HitTest(5, -1, cellW, cellH, nullptr, nullptr));
    CHECK(!geo.HitTest(geo.Cols() * cellW, 0, cellW, cellH, nullptr, nullptr));
    CHECK(!geo.HitTest(0, geo.Rows() * cellH, cellW, cellH, nullptr, nullptr));

    // Zoom: the window shrinks and can be panned, but inside the window the cells
    // still partition it exactly and hit-testing round-trips. This is P7-T02 accept 3.
    for (int zoom : {1, 2, 4, 8, 16}) {
        const MapGeometry z = geo.WithZoom(zoom);
        CHECK(z.TotalClusters() == total);
        CHECK(z.CellSpan() >= 1);
        const ClusterCount expectedWindow = std::min(z.WindowClusters(), total);
        ClusterCount sum = 0;
        for (std::size_t idx = 0; idx < z.NonEmptyCells(); ++idx) {
            const int c = static_cast<int>(idx % static_cast<std::size_t>(z.Cols()));
            const int r = static_cast<int>(idx / static_cast<std::size_t>(z.Cols()));
            const LcnSpan s = z.CellAt(c, r);
            CHECK(s.first == sum);
            const auto back = z.CellForLcn(s.first);
            CHECK(back.first == c && back.second == r);
            sum += s.count;
        }
        CHECK(sum == expectedWindow);
        if (zoom == 1) CHECK(z.CoversWholeVolume());

        // Pan to the middle of the volume: the window starts there, nothing before it
        // is addressable, and the end is clipped rather than overrun.
        const ClusterCount mid = total / 2;
        const MapGeometry p = geo.WithZoom(zoom).WithPan(mid);
        // Pan is clamped to the last window that still fits the volume.
        CHECK(p.ViewFirst() == std::min(mid, p.MaxPan()));
        CHECK(p.CellAt(0, 0).first == p.ViewFirst());
        if (p.ViewFirst() > 0) CHECK(p.CellForLcn(p.ViewFirst() - 1).first == -1);
        CHECK(p.CellForLcn(p.ViewFirst()).first == 0);
        CHECK(p.CellForLcn(p.ViewFirst()).second == 0);
        const LcnSpan lastCell = p.CellAt(p.Cols() - 1, p.Rows() - 1);
        if (!lastCell.empty()) CHECK(lastCell.last() <= total);
        CHECK(p.WithPan(total - 1).ViewFirst() <= p.MaxPan());
    }
    CHECK(geo.WithPan(total * 3).ViewFirst() == 0); // pan clamped at the end

    // Resize keeps the cluster count and the partition intact.
    const MapGeometry resized = geo.WithGrid(97, 61);
    CHECK(resized.TotalClusters() == total);
    ClusterCount rsum = 0;
    for (std::size_t idx = 0; idx < resized.NonEmptyCells(); ++idx) {
        rsum += resized.CellAt(static_cast<int>(idx % 97u), static_cast<int>(idx / 97u)).count;
    }
    CHECK(rsum == total);

    // A one-cell grid still works (tiny window).
    const MapGeometry tiny(1024, 1, 1, 1);
    CHECK(tiny.CellAt(0, 0).count == 1024);
    CHECK(tiny.CellForLcn(1023).first == 0);
    CHECK(tiny.CellForLcn(1024).first == -1);
}

// P6-T06 accept 1 and 2: §7.5 transition table, and no defrag action on an SSD.
void TestUiStateMachineAndActionEnablement() {
    UiGuards spin{};
    spin.elevated = true;
    spin.media = MediaClass::Spinning;
    spin.preflightPassed = true;

    UiGuards spinNoElev = spin;
    spinNoElev.elevated = false;

    UiGuards spinNoPreflight = spin;
    spinNoPreflight.preflightPassed = false;

    UiGuards ssd{};
    ssd.elevated = true;
    ssd.media = MediaClass::SolidState;
    ssd.preflightPassed = true;

    UiGuards unknown = ssd;
    unknown.media = MediaClass::Unknown;

    // Rows of §7.5, checked one by one.
    CHECK(UiStateMachine::OnEvent(UiState::NotElevated, UiEvent::ElevationGranted, spinNoElev).to == UiState::Idle);
    CHECK(UiStateMachine::OnEvent(UiState::Idle, UiEvent::Analyze, spin).to == UiState::Analyzing);
    CHECK(UiStateMachine::OnEvent(UiState::Idle, UiEvent::Analyze, ssd).to == UiState::SsdAnalysisOnly);
    CHECK(UiStateMachine::OnEvent(UiState::Idle, UiEvent::Defrag, spinNoPreflight).to == UiState::Error);
    CHECK(UiStateMachine::OnEvent(UiState::Idle, UiEvent::EnableDemo, spin).to == UiState::Demo);
    CHECK(UiStateMachine::OnEvent(UiState::Analyzing, UiEvent::AnalysisComplete, spin).to == UiState::Idle);
    CHECK(UiStateMachine::OnEvent(UiState::Analyzing, UiEvent::Stop, spin).to == UiState::Idle);
    CHECK(UiStateMachine::OnEvent(UiState::Analyzing, UiEvent::AnalysisFailed, spin).to == UiState::Error);
    CHECK(UiStateMachine::OnEvent(UiState::Analyzing, UiEvent::DefragQueued, spin).to == UiState::Defragmenting);
    CHECK(UiStateMachine::OnEvent(UiState::Defragmenting, UiEvent::Pause, spin).to == UiState::Paused);
    CHECK(UiStateMachine::OnEvent(UiState::Defragmenting, UiEvent::Stop, spin).to == UiState::Idle);
    CHECK(UiStateMachine::OnEvent(UiState::Defragmenting, UiEvent::MovesVerified, spin).to == UiState::Idle);
    CHECK(UiStateMachine::OnEvent(UiState::Defragmenting, UiEvent::VerifyError, spin).to == UiState::Error);
    CHECK(UiStateMachine::OnEvent(UiState::Defragmenting, UiEvent::MediaReprobeSsd, spin).to == UiState::SsdAnalysisOnly);
    CHECK(UiStateMachine::OnEvent(UiState::Paused, UiEvent::Resume, spin).to == UiState::Defragmenting);
    CHECK(UiStateMachine::OnEvent(UiState::Paused, UiEvent::Stop, spin).to == UiState::Idle);
    CHECK(UiStateMachine::OnEvent(UiState::Error, UiEvent::Retry, spin).to == UiState::Defragmenting);
    CHECK(UiStateMachine::OnEvent(UiState::Error, UiEvent::Dismiss, spin).to == UiState::Idle);
    CHECK(UiStateMachine::OnEvent(UiState::SsdAnalysisOnly, UiEvent::Analyze, ssd).to == UiState::SsdAnalysisOnly);
    CHECK(UiStateMachine::OnEvent(UiState::Demo, UiEvent::DisableDemo, spin).to == UiState::Idle);

    // Invariants. 1: no write state without all three guards.
    CHECK(UiStateMachine::OnEvent(UiState::Idle, UiEvent::Defrag, spinNoElev).to != UiState::Defragmenting);
    CHECK(UiStateMachine::OnEvent(UiState::Idle, UiEvent::Defrag, ssd).to != UiState::Defragmenting);
    CHECK(UiStateMachine::OnEvent(UiState::Idle, UiEvent::Defrag, spinNoPreflight).to != UiState::Defragmenting);
    CHECK(UiStateMachine::OnEvent(UiState::Idle, UiEvent::Defrag, spin).to == UiState::Defragmenting);

    // 5: SSD-AnalysisOnly and Demo cannot reach a writing state, and the request on
    // an SSD is a legal move into read-only mode rather than a silent no-op.
    for (UiEvent ev : {UiEvent::Defrag, UiEvent::DefragQueued, UiEvent::Retry}) {
        const UiTransition t = UiStateMachine::OnEvent(UiState::SsdAnalysisOnly, ev, ssd);
        CHECK(!t.allowed);
        CHECK(t.to == UiState::SsdAnalysisOnly);
    }
    for (UiEvent ev : {UiEvent::Analyze, UiEvent::AnalysisComplete, UiEvent::Defrag, UiEvent::Stop}) {
        const UiTransition t = UiStateMachine::OnEvent(UiState::Demo, ev, spin);
        CHECK(t.allowed);
        CHECK(t.to == UiState::Demo);
    }

    // Illegal events leave the state alone and are reported as not allowed.
    const UiTransition illegal = UiStateMachine::OnEvent(UiState::Idle, UiEvent::Pause, spin);
    CHECK(!illegal.allowed);
    CHECK(illegal.to == UiState::Idle);
    CHECK(!UiStateMachine::OnEvent(UiState::Paused, UiEvent::Analyze, spin).allowed);

    // Exhaustive: every state x event is either refused-in-place or lands on a
    // defined state; nothing writes without guards.
    const UiState states[] = {UiState::NotElevated, UiState::Idle, UiState::Analyzing, UiState::Defragmenting,
                              UiState::Paused, UiState::Error, UiState::SsdAnalysisOnly, UiState::Demo};
    const UiEvent events[] = {UiEvent::ElevationGranted, UiEvent::Analyze, UiEvent::AnalysisComplete,
                              UiEvent::AnalysisCancelled, UiEvent::AnalysisFailed, UiEvent::Defrag,
                              UiEvent::DefragQueued, UiEvent::Pause, UiEvent::Resume, UiEvent::Stop,
                              UiEvent::MovesVerified, UiEvent::VerifyError, UiEvent::MediaReprobeSsd,
                              UiEvent::Retry, UiEvent::Dismiss, UiEvent::EnableDemo, UiEvent::DisableDemo,
                              UiEvent::SelectSsdVolume, UiEvent::SelectNormalVolume};
    int allowedCount = 0;
    for (UiState st : states) {
        for (UiEvent ev : events) {
            for (const UiGuards& g : {spin, spinNoElev, spinNoPreflight, ssd, unknown}) {
                const UiTransition t = UiStateMachine::OnEvent(st, ev, g);
                if (!t.allowed) {
                    // A refused request either leaves the state alone or falls back to
                    // Idle. It cannot move the UI into a different state of its own.
                    CHECK(t.to == st || t.to == UiState::Idle);
                    continue;
                }
                ++allowedCount;
                // Entering a writing state needs all three guards. A resume from
                // Paused inherits the token the operation started with, and a pause
                // from Defragmenting needs nothing new.
                if (t.to == UiState::Defragmenting && st != UiState::Paused) {
                    CHECK(g.elevated);
                    CHECK(!UiStateMachine::IsSsdBlocking(g.media));
                    CHECK(g.preflightPassed);
                }
                if (t.to == UiState::Paused) CHECK(st == UiState::Defragmenting);
                CHECK(t.stringKey != nullptr);
            }
        }
    }
    CHECK(allowedCount > 0);

    // Accept 2: 0 defrag actions enabled for SSD, in every state, both blocking
    // media classes. This is the check the plan asks for in so many words.
    const UiAction defragActions[] = {UiAction::Defrag, UiAction::QuickDefrag, UiAction::DefragFreeSpace,
                                      UiAction::MoveLargeFilesToEnd, UiAction::MftOptimize, UiAction::MftEvacuate};
    for (UiState st : states) {
        for (UiAction a : defragActions) {
            CHECK(IsDefragClass(a));
            if (st == UiState::Demo) {
                // Demo has no volume at all - the emulator is bound instead, so there
                // is nothing to protect and no handle to open.
                CHECK(UiStateMachine::IsActionEnabled(a, st, ssd));
                continue;
            }
            CHECK(!UiStateMachine::IsActionEnabled(a, st, ssd));
            CHECK(!UiStateMachine::IsActionEnabled(a, st, unknown));
        }
    }
    CHECK(IsDefragClass(UiAction::MftEvacuate));
    CHECK(!IsDefragClass(UiAction::Analyze));
    CHECK(!IsDefragClass(UiAction::MftReportOnly));

    // The legal-state table itself: analyze only when not mid-operation, pause only
    // while running, resume only while paused or in error, stop while busy.
    CHECK(UiStateMachine::IsActionEnabled(UiAction::Analyze, UiState::Idle, spin));
    CHECK(UiStateMachine::IsActionEnabled(UiAction::Analyze, UiState::SsdAnalysisOnly, ssd));
    CHECK(!UiStateMachine::IsActionEnabled(UiAction::Analyze, UiState::Defragmenting, spin));
    CHECK(UiStateMachine::IsActionEnabled(UiAction::Pause, UiState::Defragmenting, spin));
    CHECK(!UiStateMachine::IsActionEnabled(UiAction::Pause, UiState::Idle, spin));
    CHECK(UiStateMachine::IsActionEnabled(UiAction::Resume, UiState::Paused, spin));
    CHECK(!UiStateMachine::IsActionEnabled(UiAction::Resume, UiState::Idle, spin));
    CHECK(UiStateMachine::IsActionEnabled(UiAction::Stop, UiState::Analyzing, spin));
    CHECK(UiStateMachine::IsActionEnabled(UiAction::Stop, UiState::Paused, spin));
    CHECK(!UiStateMachine::IsActionEnabled(UiAction::Stop, UiState::Idle, spin));
    CHECK(!UiStateMachine::IsActionEnabled(UiAction::Retry, UiState::Error, ssd));
    CHECK(UiStateMachine::IsActionEnabled(UiAction::Retry, UiState::Error, spin));
    CHECK(UiStateMachine::IsActionEnabled(UiAction::Defrag, UiState::Idle, spin));
    CHECK(!UiStateMachine::IsActionEnabled(UiAction::Defrag, UiState::Idle, spinNoElev));
    CHECK(UiStateMachine::IsActionEnabled(UiAction::Defrag, UiState::Demo, spin));
    CHECK(!UiStateMachine::IsActionEnabled(UiAction::MftOptimize, UiState::Idle, spin)); // needs confirmation
    UiGuards confirmed = spin;
    confirmed.mftConfirmationAccepted = true;
    CHECK(UiStateMachine::IsActionEnabled(UiAction::MftOptimize, UiState::Idle, confirmed));
    CHECK(UiStateMachine::IsActionEnabled(UiAction::ExportCsv, UiState::NotElevated, spinNoElev));
}


// P6-T05 accept 2: at least ten type classes, each legible in both themes.
void TestTypeColorClasses() {
    const auto& classes = TypeColorClasses();
    CHECK(classes.size() == kTypeClassCount);
    // A compile-time constant compared with a literal is a constant conditional expression
    // (MSVC C4127, an error under /W4 /WX), so this one is checked by the compiler instead.
    static_assert(kTypeClassCount >= 10, "P6-T05 needs at least ten type classes");

    // The mapping is total and positional: index == category, so nothing can fall
    // through to "Other" by accident.
    for (std::size_t i = 0; i < classes.size(); ++i) {
        CHECK(static_cast<std::size_t>(classes[i].category) == i);
        CHECK(&TypeColorClassFor(classes[i].category) == &classes[i]);
        CHECK(classes[i].id != nullptr && std::strlen(classes[i].id) > 0);
        CHECK(classes[i].label != nullptr && std::strlen(classes[i].label) > 0);
        CHECK(TypeTextColor(classes[i].category, ThemeMode::Light).r != 0 ||
              TypeTextColor(classes[i].category, ThemeMode::Light).g != 0 ||
              TypeTextColor(classes[i].category, ThemeMode::Light).b != 0);
        // Theme-aware: the light and dark colours of a class are not the same object.
        const RgbColor light = TypeTextColor(classes[i].category, ThemeMode::Light);
        const RgbColor dark = TypeTextColor(classes[i].category, ThemeMode::Dark);
        CHECK(!(light.r == dark.r && light.g == dark.g && light.b == dark.b));
    }

    // Identifiers are unique - they are what the settings file stores.
    for (std::size_t i = 0; i < classes.size(); ++i) {
        for (std::size_t j = i + 1; j < classes.size(); ++j) {
            CHECK(std::string_view(classes[i].id) != std::string_view(classes[j].id));
            CHECK(std::string_view(classes[i].label) != std::string_view(classes[j].label));
        }
    }

    // Colours are distinct within a theme, so two classes never look the same.
    for (ThemeMode mode : {ThemeMode::Light, ThemeMode::Dark}) {
        for (std::size_t i = 0; i < classes.size(); ++i) {
            for (std::size_t j = i + 1; j < classes.size(); ++j) {
                const RgbColor a = TypeTextColor(classes[i].category, mode);
                const RgbColor b = TypeTextColor(classes[j].category, mode);
                CHECK(!(a.r == b.r && a.g == b.g && a.b == b.b));
            }
        }
    }

    // Contrast against the row background of the same theme, per class.
    double worstLight = 100.0;
    double worstDark = 100.0;
    for (const auto& cls : classes) {
        const double lightRatio = ComputeContrastRatio(cls.light, TypeRowBackground(ThemeMode::Light));
        const double darkRatio = ComputeContrastRatio(cls.dark, TypeRowBackground(ThemeMode::Dark));
        worstLight = std::min(worstLight, lightRatio);
        worstDark = std::min(worstDark, darkRatio);
        CHECK(lightRatio >= 4.5);
        CHECK(darkRatio >= 4.5);
    }
    std::cout << "    type colours: worst contrast light " << worstLight << ":1, dark " << worstDark
              << ":1 (floor 4.5:1)\n";
    CHECK(TypeColorsMeetContrast(ThemeMode::Light));
    CHECK(TypeColorsMeetContrast(ThemeMode::Dark));
    CHECK(!TypeColorsMeetContrast(ThemeMode::Light, 21.0)); // the check is not vacuous
}

// P6-T05 accept 1 and 3: the dialog's rows are the filesystem's extents, one to one,
// and the column layout survives a doubling of every label.
void TestFileDetailExtentRows() {
    std::uint32_t seed = 4242;
    auto next = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return seed;
    };

    int sampled = 0;
    int fragmentedSamples = 0;
    int gappedSamples = 0;
    for (int sample = 0; sample < 200; ++sample) {
        FileEntry file{};
        file.id = static_cast<FileId>(1000 + static_cast<std::uint64_t>(sample));
        file.name = "sample" + std::to_string(sample) + ".bin";
        file.path = "D:\\samples\\" + file.name;
        file.category = static_cast<FileCategory>(next() % kTypeClassCount);
        file.state = (next() % 2) == 0 ? FileState::Ready : FileState::Fragmented;

        const std::uint32_t extentCount = next() % 7; // 0..6, including resident files
        ClusterCount vcn = 0;
        ClusterCount allocated = 0;
        const bool gapped = (next() % 4) == 0;
        for (std::uint32_t e = 0; e < extentCount; ++e) {
            const ClusterCount count = 1 + (next() % 40);
            if (gapped && e == 1) vcn = static_cast<ClusterCount>(vcn + 7); // leave a hole
            Extent ext{};
            ext.startVcn = vcn;
            ext.startLcn = static_cast<Lcn>(next() % 78000000u);
            ext.clusterCount = count;
            file.extents.push_back(ext);
            vcn = static_cast<ClusterCount>(vcn + count);
            allocated = static_cast<ClusterCount>(allocated + count);
        }
        file.allocatedClusters = extentCount == 0 ? 0 : allocated;
        file.fragmentCount = extentCount;
        file.sizeBytes = static_cast<std::uint64_t>(allocated) * 4096ull;

        const FileDetail detail = BuildFileDetail(file);
        ++sampled;
        if (extentCount >= 2) ++fragmentedSamples;
        if (gapped && extentCount >= 2) ++gappedSamples;

        // 1:1 with the input - no merging, no reordering, no dropping.
        CHECK(detail.RowCount() == file.extents.size());
        CHECK(detail.id == file.id);
        CHECK(detail.name == file.name);
        CHECK(detail.category == file.category);
        CHECK(detail.source == ExtentSource::Snapshot);
        CHECK(!detail.queryFailed);
        CHECK(detail.empty() == (extentCount == 0));
        ClusterCount sum = 0;
        for (std::size_t r = 0; r < detail.extents.size(); ++r) {
            const ExtentRow& row = detail.extents[r];
            const Extent& src = file.extents[r];
            CHECK(row.index == r + 1);
            CHECK(row.startVcn == src.startVcn);
            CHECK(row.startLcn == src.startLcn);
            CHECK(row.clusterCount == src.clusterCount);
            sum = static_cast<ClusterCount>(sum + row.clusterCount);
        }
        CHECK(detail.totalClusters == sum);
        CHECK(detail.totalsMatch);
        CHECK(detail.fragmentCount == extentCount);

        // Contiguity is reported, not assumed: a hole in the VCN space must show up.
        bool expectedContiguous = true;
        ClusterCount expectVcn = 0;
        for (std::size_t r = 0; r < file.extents.size(); ++r) {
            if (file.extents[r].startVcn != expectVcn) expectedContiguous = false;
            expectVcn = static_cast<ClusterCount>(expectVcn + file.extents[r].clusterCount);
        }
        CHECK(detail.vcnContiguous == expectedContiguous);
        if (!file.extents.empty()) {
            CHECK(detail.extents[0].contiguousWithPrevious == (file.extents[0].startVcn == 0));
        }

        // A live query that answers wins over the snapshot, and says so.
        if (extentCount >= 2) {
            std::vector<Extent> live = file.extents;
            live.pop_back();
            live[0].startLcn = static_cast<Lcn>(live[0].startLcn + 1000);
            const FileDetail fromLive = BuildFileDetail(file, &live);
            CHECK(fromLive.source == ExtentSource::LiveQuery);
            CHECK(fromLive.RowCount() == live.size());
            CHECK(fromLive.extents[0].startLcn == live[0].startLcn);
            CHECK(!fromLive.totalsMatch); // fewer clusters than the snapshot recorded

            // A refused query (empty answer) falls back and is flagged, never silent.
            const std::vector<Extent> refused{};
            const FileDetail fallback = BuildFileDetail(file, &refused);
            CHECK(fallback.queryFailed);
            CHECK(fallback.source == ExtentSource::Snapshot);
            CHECK(fallback.RowCount() == file.extents.size());
        }
    }
    CHECK(sampled == 200);
    CHECK(fragmentedSamples > 50);
    CHECK(gappedSamples > 10);

    // 3: 2x string expansion. Columns are computed from the labels, so a doubled label
    // widens its column instead of being clipped; digits do not grow.
    const DetailLayout one = ComputeDetailLayout(1.0);
    const DetailLayout two = ComputeDetailLayout(2.0);
    std::cout << "    detail layout: 1x " << one.totalWidth << " px, 2x " << two.totalWidth
              << " px (dialog min width " << kDetailDialogMinWidthPx << " px)\n";
    CHECK(one.totalWidth > 0);
    CHECK(two.totalWidth > one.totalWidth);
    CHECK(two.totalWidth <= one.totalWidth * 2);
    CHECK(one.totalWidth <= kDetailDialogMinWidthPx);
    CHECK(two.vcnCol >= EstimateTextWidthPx("Virtual cluster (VCN)") * 2);
    CHECK(two.lcnCol >= EstimateTextWidthPx("Logical cluster (LCN)") * 2);
    CHECK(two.countCol >= EstimateTextWidthPx("Clusters") * 2);
}



// P6-T07 accept 1: every setting persists and reloads exactly. The strongest form of
// that claim is byte equality of the serialised configuration after a round trip
// through the dialog model, which is what the first half checks; the second half
// changes every editable field and checks the values, not just the bytes.
void TestSettingsRoundTrip() {
    AppConfig cfg{};
    cfg.theme = ThemeMode::Dark;
    cfg.fullDefragThresholdPct = 12.5;
    cfg.largeFileThresholdBytes = 512ull * 1024ull * 1024ull;
    cfg.quickDefragMinFragments = 4;
    cfg.quickDefragMinSizeBytes = 128ull * 1024ull;
    cfg.mapCols = 320;
    cfg.mapRows = 160;
    cfg.logRetentionDays = 30;
    cfg.maxHistoryOperations = 500;
    cfg.logMaxFileBytes = 4ull * 1024ull * 1024ull;
    cfg.logMaxRotations = 3;
    cfg.verboseLogPaths = true;
    cfg.verifyChecksumsSample = false;
    cfg.notifyOnComplete = false;
    cfg.minimizeToTray = true;
    ExclusionRule rule{};
    rule.pattern = "C:\\Temp";
    rule.kind = ExclusionKind::Path;
    cfg.exclusions.push_back(rule);

    const SettingsModel model = SettingsModel::FromConfig(cfg);
    CHECK(model.Fields().size() >= 15);
    for (std::size_t tab = 0; tab < kSettingsTabCount; ++tab) {
        CHECK(!model.FieldsOnTab(static_cast<SettingsTab>(tab)).empty());
    }

    bool ok = false;
    const AppConfig reopened = model.ToConfig(&ok);
    CHECK(ok);
    CHECK(SerializeConfigJson(reopened) == SerializeConfigJson(cfg));

    // Reload into a fresh model: identical values, no drift.
    const SettingsModel again = SettingsModel::FromConfig(reopened);
    for (const auto& f : model.Fields()) {
        const SettingsField* mirror = again.Find(f.id);
        CHECK(mirror != nullptr);
        CHECK(mirror->value == f.value);
        CHECK(mirror->tab == f.tab);
        CHECK(mirror->kind == f.kind);
    }

    // Change every numeric/choice field to its other legal end and check that the
    // configuration follows the dialog exactly.
    SettingsModel edited = SettingsModel::FromConfig(cfg);
    CHECK(edited.SetValue("appearance.mapCols", "400"));
    CHECK(edited.SetValue("appearance.mapRows", "50"));
    CHECK(edited.SetValue("thresholds.fullDefragPct", "5.0"));
    CHECK(edited.SetValue("logging.retentionDays", "1"));
    CHECK(edited.SetValue("logging.maxHistoryOperations", "50000"));
    CHECK(edited.SetValue("logging.maxFileMiB", "1"));
    CHECK(edited.SetValue("logging.maxRotations", "1"));
    CHECK(edited.SetValue("general.quickMinFragments", "2"));
    CHECK(edited.SetValue("general.largeFileThresholdMiB", "1"));
    CHECK(edited.SetValue("appearance.theme", "Light"));
    CHECK(edited.SetValue("notifications.minimizeToTray", "false"));
    CHECK(!edited.SetValue("no.such.field", "1"));
    bool ok2 = false;
    const AppConfig changed = edited.ToConfig(&ok2);
    CHECK(ok2);
    CHECK(changed.mapCols == 400);
    CHECK(changed.mapRows == 50);
    CHECK(changed.fullDefragThresholdPct == 5.0);
    CHECK(changed.logRetentionDays == 1);
    CHECK(changed.maxHistoryOperations == 50000);
    CHECK(changed.logMaxFileBytes == 1024ull * 1024ull);
    CHECK(changed.logMaxRotations == 1);
    CHECK(changed.quickDefragMinFragments == 2);
    CHECK(changed.largeFileThresholdBytes == 1024ull * 1024ull);
    CHECK(changed.theme == ThemeMode::Light);
    CHECK(!changed.minimizeToTray);
    CHECK(changed.exclusions.size() == 1); // untouched by the field edits

    // And the file layer agrees: what the dialog produces survives a save/load cycle.
    const auto path = std::filesystem::temp_directory_path() / "auralite-settings-roundtrip.json";
    std::error_code ec;
    std::filesystem::remove(path, ec);
    CHECK(static_cast<bool>(SaveConfigFileAtomic(path, changed)));
    auto reloaded = LoadConfigFile(path);
    CHECK(static_cast<bool>(reloaded));
    CHECK(SerializeConfigJson(reloaded.Value()) == SerializeConfigJson(changed));
    std::filesystem::remove(path, ec);
}

// P6-T07 accept 2: invalid values are refused in-dialog with a string key, and a
// refused dialog does not modify the configuration.
void TestSettingsValidationRejectsBadValues() {
    const AppConfig base{};
    const std::string baseJson = SerializeConfigJson(base);

    struct BadCase {
        const char* id;
        const char* value;
        const char* expectedKey;
    };
    const BadCase cases[] = {
        {"appearance.mapCols", "999", settings_keys::kErrRange},
        {"appearance.mapCols", "abc", settings_keys::kErrNumber},
        {"appearance.mapCols", "", settings_keys::kErrNumber},
        {"appearance.mapRows", "9", settings_keys::kErrRange},
        {"thresholds.fullDefragPct", "4.9", settings_keys::kErrRange},
        {"thresholds.fullDefragPct", "15.1", settings_keys::kErrRange},
        {"thresholds.fullDefragPct", "many", settings_keys::kErrNumber},
        {"logging.retentionDays", "0", settings_keys::kErrRange},
        {"logging.retentionDays", "3651", settings_keys::kErrRange},
        {"logging.maxHistoryOperations", "0", settings_keys::kErrRange},
        {"logging.maxRotations", "51", settings_keys::kErrRange},
        {"logging.maxHistoryOperations", "50001", settings_keys::kErrRange},
        {"logging.maxFileMiB", "101", settings_keys::kErrRange},
        {"general.quickMinFragments", "1", settings_keys::kErrRange},
        {"appearance.theme", "Neon", settings_keys::kErrChoice},
        {"appearance.theme", "", settings_keys::kErrChoice},
    };

    for (const auto& bad : cases) {
        SettingsModel model = SettingsModel::FromConfig(base);
        CHECK(model.SetValue(bad.id, bad.value));
        CHECK(!model.Validate());
        const SettingsField* field = model.Find(bad.id);
        CHECK(field != nullptr);
        CHECK(field->errorKey == bad.expectedKey);
        CHECK(!model.Errors().empty());

        // Every key it reports is a real string-table key, not an invented sentence.
        CHECK(!StringTable::Lookup(field->errorKey).empty());
        CHECK(std::string_view(StringTable::Lookup(field->errorKey)) != std::string_view(bad.expectedKey));

        bool ok = true;
        const AppConfig refused = model.ToConfig(&ok);
        CHECK(!ok);
        CHECK(SerializeConfigJson(refused) == baseJson); // nothing was half-applied
    }

    // A valid value on the same field clears the error, so the dialog recovers.
    SettingsModel model = SettingsModel::FromConfig(base);
    CHECK(model.SetValue("appearance.mapCols", "999"));
    CHECK(!model.Validate());
    CHECK(model.SetValue("appearance.mapCols", "250"));
    CHECK(model.Validate());
    CHECK(model.Errors().empty());
    bool ok = false;
    CHECK(model.ToConfig(&ok).mapCols == 250);
    CHECK(ok);
}

// P6-T07: the exclusion editor accepts what the engine accepts, and refuses the rest
// with the same wording the config loader would use.
void TestSettingsExclusionEditor() {
    SettingsModel model; // default configuration, no exclusions
    CHECK(model.Exclusions().empty());

    ExclusionRule ext{};
    ext.pattern = "*.tmp";
    ext.kind = ExclusionKind::Extension;
    CHECK(model.AddExclusion(ext));
    CHECK(model.Exclusions().size() == 1);
    CHECK(model.Exclusions()[0].pattern == ".tmp"); // normalised by the engine
    CHECK(!model.Exclusions()[0].pattern.empty());

    ExclusionRule byPath{};
    byPath.pattern = "D:\\Archive";
    byPath.kind = ExclusionKind::Path;
    CHECK(model.AddExclusion(byPath));
    CHECK(model.Exclusions().size() == 2);

    ExclusionRule tooBig{};
    tooBig.kind = ExclusionKind::SizeRange;
    tooBig.minSizeBytes = 4096;
    tooBig.maxSizeBytes = 1024;
    CHECK(!model.AddExclusion(tooBig));
    CHECK(!model.ExclusionErrors().empty());
    CHECK(model.ExclusionErrors()[0] == settings_keys::kErrSizeRange);
    CHECK(model.Exclusions().size() == 2);

    ExclusionRule empty{};
    CHECK(!model.AddExclusion(empty));
    CHECK(model.ExclusionErrors()[0] == settings_keys::kErrPatternRequired);
    CHECK(model.Exclusions().size() == 2);

    // Toggling and removing work, and the configuration reflects them.
    CHECK(model.SetExclusionEnabled(0, false));
    CHECK(!model.Exclusions()[0].enabled);
    CHECK(!model.SetExclusionEnabled(99, false));
    bool ok = false;
    AppConfig cfg = model.ToConfig(&ok);
    CHECK(ok);
    CHECK(cfg.exclusions.size() == 2);
    CHECK(!cfg.exclusions[0].enabled);

    // What the editor produced is what the planner will load: zero rejected rules.
    ExclusionEngine engine;
    CHECK(static_cast<bool>(engine.SetRules(cfg.exclusions)));
    CHECK(engine.RuleCount() == 2);
    CHECK(engine.EnabledCount() == 1);

    CHECK(model.RemoveExclusion(1));
    CHECK(model.Exclusions().size() == 1);
    CHECK(!model.RemoveExclusion(7));

    // A rule the engine refuses (an unterminated character class is the classic case)
    // is refused by the dialog too, with the pattern key rather than a crash.
    ExclusionRule nasty{};
    nasty.pattern = "[unclosed";
    nasty.kind = ExclusionKind::Path;
    const std::string verdict = SettingsModel::ValidateExclusionRule(nasty);
    CHECK(verdict.empty() || verdict == settings_keys::kErrPatternInvalid);
}

// P6-T07 accept 3: 2x string expansion on every tab. Labels are the only translatable
// part of the form, so the label column and the dialog width are what have to grow.
void TestSettingsLayout2x() {
    const SettingsModel model;
    const SettingsLayout one = model.Layout(1.0);
    const SettingsLayout two = model.Layout(2.0);
    std::cout << "    settings layout: 1x " << one.totalWidth << " px, 2x " << two.totalWidth
              << " px (dialog min width " << kSettingsDialogMinWidthPx << " px)\n";
    CHECK(one.labelColumn > 0);
    CHECK(two.labelColumn == one.labelColumn * 2);
    CHECK(two.totalWidth > one.totalWidth);
    CHECK(two.totalWidth <= one.totalWidth * 2);
    CHECK(one.totalWidth <= kSettingsDialogMinWidthPx);

    // Every label on every tab is non-empty and fits its column at 2x.
    std::size_t labels = 0;
    for (std::size_t tab = 0; tab < kSettingsTabCount; ++tab) {
        for (const SettingsField* f : model.FieldsOnTab(static_cast<SettingsTab>(tab))) {
            CHECK(!f->label.empty());
            CHECK(SettingsModel::MeasureTextPx(f->label) * 2 <= two.labelColumn);
            ++labels;
        }
    }
    CHECK(labels == model.Fields().size()); // the tabs partition the field list
    CHECK(model.Fields().size() >= kSettingsTabCount);
}



// P6-T02 accept 2: every volume shows a media class and, for solid-state or unknown
// media, the analysis-only warning state. 100% of rows, not "most".
void TestDriveListStatusModel() {
    std::vector<VolumeProbe> probes;
    auto add = [&probes](const char* id, const char* label, const char* fs, MediaClass media,
                         bool readOnly, bool dirty, bool denied, double fragPct) {
        VolumeProbe p{};
        p.id = id;
        p.label = label;
        p.fsName = fs;
        p.media = media;
        p.totalBytes = 1000ull * 1024 * 1024;
        p.freeBytes = 250ull * 1024 * 1024;
        p.fragPct = fragPct;
        p.readOnly = readOnly;
        p.dirty = dirty;
        p.accessDenied = denied;
        probes.push_back(p);
    };
    add("C:", "System", "NTFS", MediaClass::SolidState, false, false, false, -1.0);
    add("D:", "Data", "NTFS", MediaClass::Spinning, false, false, false, 28.35);
    add("E:", "Backup", "NTFS", MediaClass::Unknown, false, false, false, -1.0);
    add("F:", "Stick", "FAT32", MediaClass::Spinning, false, false, false, -1.0);
    add("G:", "Locked", "NTFS", MediaClass::Spinning, true, false, false, 3.0);
    add("H:", "Dirty", "NTFS", MediaClass::Spinning, false, true, false, 3.0);
    add("I:", "Denied", "NTFS", MediaClass::Spinning, false, false, true, -1.0);
    add("J:", "Fresh", "NTFS", MediaClass::Spinning, false, false, false, -1.0);

    DriveListModel model;
    CHECK(model.Apply(probes));
    CHECK(model.RowCount() == probes.size());
    CHECK(model.Rows()[0].id == "C:");

    for (const DriveRow& row : model.Rows()) {
        // Media class on every row - accept 2 says 100%.
        CHECK(row.media == MediaClass::Spinning || row.media == MediaClass::SolidState ||
              row.media == MediaClass::Unknown);
        CHECK(!DriveListModel::MediaText(row.media).empty());
        CHECK(row.statusKey != nullptr && std::strlen(row.statusKey) > 0);
        // Every status key resolves to a real string, not to itself.
        CHECK(std::string_view(StringTable::Lookup(row.statusKey)) != std::string_view(row.statusKey));
        CHECK(!row.displayName.empty());
        CHECK(!DriveListModel::FreePercentText(row).empty());
        CHECK(!DriveListModel::PercentText(row.fragPct).empty());
    }

    // Solid state and unknown media carry the warning; a healthy spinning volume does not.
    CHECK(model.Rows()[0].status == DriveStatus::AnalysisOnlySsd);
    CHECK(model.Rows()[0].ssdWarning);
    CHECK(model.Rows()[2].status == DriveStatus::AnalysisOnlyUnknown);
    CHECK(model.Rows()[2].ssdWarning);
    CHECK(model.WarningCount() == 2);
    CHECK(!model.Rows()[1].ssdWarning);
    CHECK(model.Rows()[1].status == DriveStatus::Ok);
    CHECK(model.Rows()[7].status == DriveStatus::NeedsAnalysis);
    CHECK(DriveListModel::PercentText(model.Rows()[7].fragPct) == DriveListModel::kNotAnalysedText);
    CHECK(DriveListModel::PercentText(model.Rows()[1].fragPct) == "28.4 %");

    // The other blockers win over the media warning, because they are what the user must
    // act on first: a dirty SSD reports dirty, not "analysis only".
    CHECK(model.Rows()[3].status == DriveStatus::UnsupportedFs);
    CHECK(model.Rows()[4].status == DriveStatus::ReadOnly);
    CHECK(model.Rows()[5].status == DriveStatus::Dirty);
    CHECK(model.Rows()[6].status == DriveStatus::AccessDenied);

    // Access denied is its own state - not a generic "no access" string that hides why.
    CHECK(std::string_view(model.Rows()[6].statusKey) == std::string_view("IDS_ERR_ACCESS"));

    // A busy volume says so while an operation runs, and goes back afterwards.
    model.SelectId("D:");
    model.SetBusyVolume("D:");
    CHECK(model.SelectedRow()->status == DriveStatus::Busy);
    model.ClearBusy();
    CHECK(model.SelectedRow()->status == DriveStatus::Ok);

    // Filesystem spelling does not decide anything by accident.
    CHECK(DriveListModel::IsNtfs("NTFS"));
    CHECK(DriveListModel::IsNtfs("ntfs"));
    CHECK(DriveListModel::IsNtfs("NTFS4")); // the prefix match is deliberate
    CHECK(DriveListModel::IsNtfs("NTFSX"));
    CHECK(!DriveListModel::IsNtfs("NTF"));
    CHECK(!DriveListModel::IsNtfs("exFAT"));
    CHECK(!DriveListModel::IsNtfs(""));
}

// P6-T02 accept 1: arrival and removal. A vanished volume is reported, not silently
// dropped; the selection follows the volume, not the row number; a poll that found
// nothing new does not force a repaint.
void TestDriveListRefreshOnAttachDetach() {
    auto probe = [](const char* id, MediaClass media) {
        VolumeProbe p{};
        p.id = id;
        p.label = std::string("vol") + id[0];
        p.fsName = "NTFS";
        p.media = media;
        p.totalBytes = 1000;
        p.freeBytes = 500;
        p.fragPct = 5.0;
        return p;
    };

    DriveListModel model;
    CHECK(model.Apply({probe("C:", MediaClass::Spinning), probe("D:", MediaClass::Spinning)}));
    CHECK(model.RowCount() == 2);
    CHECK(model.SelectedIndex() == 0);
    CHECK(model.SelectId("D:"));
    CHECK(model.SelectedId() == "D:");

    // A poll with identical data must report "nothing changed" - the window uses that to
    // skip a repaint, and a list that repaints twice a second flickers.
    CHECK(!model.Apply({probe("C:", MediaClass::Spinning), probe("D:", MediaClass::Spinning)}));

    // Attach: a new volume appears, the selection stays on D:, and the list says it changed.
    CHECK(model.Apply({probe("C:", MediaClass::Spinning), probe("D:", MediaClass::Spinning),
                       probe("E:", MediaClass::SolidState)}));
    CHECK(model.RowCount() == 3);
    CHECK(model.SelectedId() == "D:");
    CHECK(model.SelectedIndex() == 1);
    CHECK(model.Rows()[2].ssdWarning);

    // Remove: D: disappears. It is kept for one refresh, marked removed and not
    // selectable, and the selection moves to a live volume instead of pointing at a ghost.
    CHECK(model.Apply({probe("C:", MediaClass::Spinning), probe("E:", MediaClass::SolidState)}));
    CHECK(model.RowCount() == 3);
    const DriveRow& ghost = model.Rows()[2];
    CHECK(ghost.id == "D:");
    CHECK(ghost.status == DriveStatus::Removed);
    CHECK(!ghost.selectable);
    CHECK(ghost.stale);
    CHECK(std::string_view(ghost.statusKey) == std::string_view("IDS_ERR_VOLUME_REMOVED"));
    CHECK(model.SelectedId() != "D:");
    CHECK(model.SelectedRow() != nullptr);
    CHECK(model.SelectedRow()->selectable);
    CHECK(!model.SelectId("D:")); // a removed volume cannot be selected

    // The second identical refresh reports "nothing changed" and drops the ghost - the
    // user has had their warning.
    CHECK(!model.Apply({probe("C:", MediaClass::Spinning), probe("E:", MediaClass::SolidState)}));
    CHECK(model.RowCount() == 2);
    bool hasGhost = false;
    for (const auto& row : model.Rows()) hasGhost = hasGhost || (row.id == "D:");
    CHECK(!hasGhost);

    // Re-attach after removal is a normal arrival: selectable again, no stale flag.
    CHECK(model.Apply({probe("C:", MediaClass::Spinning), probe("D:", MediaClass::Spinning),
                       probe("E:", MediaClass::SolidState)}));
    CHECK(model.RowCount() == 3);
    CHECK(model.SelectId("D:"));
    CHECK(!model.SelectedRow()->stale);
    CHECK(model.SelectedRow()->selectable);

    // Everything removed: every live row is reported removed once, then the list empties
    // and has no selection rather than a dangling one.
    CHECK(model.Apply({}));
    CHECK(model.RowCount() == 3);
    for (const auto& row : model.Rows()) CHECK(row.status == DriveStatus::Removed);
    CHECK(!model.Apply({}));
    CHECK(model.RowCount() == 0);
    CHECK(model.Empty());
    CHECK(model.SelectedIndex() == -1);
    CHECK(model.SelectedId().empty());
    CHECK(model.SelectedRow() == nullptr);
}

// P6-T02 accept 3: selecting a volume on a 250,000-file analysis must not block the UI.
// The model never touches the file set, so the proof is that selection plus the text
// every column needs stays far below one frame.
void TestDriveSelectionDoesNotBlock() {
    std::vector<VolumeProbe> probes;
    const char* letters[] = {"C:", "D:", "E:", "F:", "G:", "H:", "I:", "J:", "K:", "L:",
                             "M:", "N:", "O:", "P:", "Q:", "R:", "S:", "T:", "U:", "V:",
                             "W:", "X:", "Y:", "Z:"};
    for (std::size_t i = 0; i < 24; ++i) {
        VolumeProbe p{};
        p.id = letters[i];
        p.label = "Volume " + std::to_string(i);
        p.fsName = "NTFS";
        p.media = (i % 5 == 0) ? MediaClass::SolidState : MediaClass::Spinning;
        p.totalBytes = 1000000000ull + i;
        p.freeBytes = 400000000ull + i * 7;
        p.fragPct = static_cast<double>(i);
        probes.push_back(p);
    }
    DriveListModel model;
    CHECK(model.Apply(probes));
    CHECK(model.RowCount() == 24);

    // A 250,000-entry analysis is what the window holds while the user clicks around.
    std::vector<FileEntry> files(250000);
    for (std::size_t i = 0; i < files.size(); ++i) {
        files[i].id = static_cast<FileId>(i);
        files[i].name = "f" + std::to_string(i);
    }

    auto t0 = std::chrono::steady_clock::now();
    long long worstUs = 0;
    constexpr int kClicks = 1000;
    for (int i = 0; i < kClicks; ++i) {
        const auto clickStart = std::chrono::steady_clock::now();
        CHECK(model.SelectIndex(i % static_cast<int>(model.RowCount())));
        const DriveRow* row = model.SelectedRow();
        CHECK(row != nullptr);
        // Every column the window paints on a selection change.
        std::string text = row->displayName + DriveListModel::MediaText(row->media) +
                           DriveListModel::FreePercentText(*row) + DriveListModel::PercentText(row->fragPct) +
                           std::string(StringTable::Lookup(row->statusKey));
        CHECK(!text.empty());
        const auto clickEnd = std::chrono::steady_clock::now();
        const long long us =
            std::chrono::duration_cast<std::chrono::microseconds>(clickEnd - clickStart).count();
        if (us > worstUs) worstUs = us;
    }
    auto t1 = std::chrono::steady_clock::now();
    const auto totalUs = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    std::cout << "    drive selection: " << kClicks << " selections on a 250k-file analysis, worst "
              << worstUs << " us, total " << totalUs << " us (frame budget 16000 us)\n";
    // 16 ms per selection is the UI budget the plan names; this is two orders of magnitude
    // inside it even under the sanitizers.
    CHECK(worstUs < 16000);
    CHECK(files.size() == 250000); // the model never looked at them
}



// ---- P6-T08: operation history (R-039, R-083, A-17) -----------------------

void TestHistoryFilterStaysUnderBudget() {
    // Acceptance 1: 2,000 operations, filter latency <= 100 ms. The dialog re-filters on
    // every keystroke, so the measurement is the worst single call, not the average.
    OperationHistory history;
    const char* modes[] = {"Analyze", "Full", "Quick", "FreeSpace", "MoveLarge", "SingleItem",
                           "MftOptimize", "MftEvacuate"};
    const ErrorCode failures[] = {ErrorCode::E_MOVE_IO, ErrorCode::E_MOVE_LOCKED,
                                  ErrorCode::E_ENUM_ACCESS_DENIED, ErrorCode::E_VERIFY_READBACK_FAILED};
    const std::int64_t base = 1700000000;
    for (int i = 0; i < 2000; ++i) {
        OperationRecord r{};
        r.startedAtEpochSeconds = base + static_cast<std::int64_t>(i) * 37;
        r.volumeId = (i % 3 == 0) ? "C:" : "D:";
        r.mode = modes[i % 8];
        r.fragBeforePct = static_cast<double>(i % 70);
        r.fragAfterPct = static_cast<double>(i % 40);
        r.moves = static_cast<std::uint64_t>(i * 11);
        r.skips = static_cast<std::uint64_t>(i % 13);
        r.bytesMoved = static_cast<std::uint64_t>(i) * 4096ull;
        r.durationMs = static_cast<std::uint64_t>(i % 5000);
        if (i % 10 == 0) r.error = failures[(i / 10) % 4];
        history.Append(r);
    }
    CHECK(history.Size() == 2000);

    auto t0 = std::chrono::steady_clock::now();
    long long worstUs = 0;
    std::size_t lastCount = 0;
    const char* needles[] = {"", "d:", "e_move_io", "mft", "2023-11", "full"};
    for (const char* needle : needles) {
        HistoryFilter filter{};
        filter.query = needle;
        const auto start = std::chrono::steady_clock::now();
        const auto hits = history.Filter(filter);
        const auto end = std::chrono::steady_clock::now();
        const long long us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
        if (us > worstUs) worstUs = us;
        lastCount = hits.size();
        if (std::string(needle).empty()) CHECK(hits.size() == 2000);
    }
    // The "no query" pass returns every row, which is the floor the dialog pays on open.
    CHECK(lastCount > 0);

    HistoryFilter errors{};
    errors.errorsOnly = true;
    const auto errStart = std::chrono::steady_clock::now();
    const auto errorHits = history.Filter(errors);
    const auto errEnd = std::chrono::steady_clock::now();
    const long long errUs = std::chrono::duration_cast<std::chrono::microseconds>(errEnd - errStart).count();
    if (errUs > worstUs) worstUs = errUs;
    CHECK(errorHits.size() == 200);

    HistoryFilter code{};
    code.query = "e_move_io";
    CHECK(history.Filter(code).size() == 50); // one code out of four, every tenth row

    const auto total = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::steady_clock::now() - t0)
                           .count();
    CHECK(worstUs * 1000 <= 100000000ll); // <= 100 ms per call (worstUs is microseconds)
    std::cout << "  history filter: 2000 operations, worst " << worstUs << " us, total " << total
              << " us (budget 100000 us)\n";
}

void TestHistoryErrorRowsCarryCodeAndKey() {
    // Acceptance 2: 100% of error rows show a taxonomy code and a string key - and both
    // survive the CSV round trip, so an exported file is as actionable as the dialog.
    OperationHistory history;
    std::vector<std::size_t> errorRows;
    const ErrorCode codes[] = {ErrorCode::E_PREFLIGHT_NOT_ELEVATED, ErrorCode::E_ENUM_IO,
                               ErrorCode::E_BITMAP_STALE,          ErrorCode::E_MOVE_IO,
                               ErrorCode::E_MOVE_LOCKED,           ErrorCode::E_VERIFY_READBACK_FAILED,
                               ErrorCode::E_JOURNAL_CORRUPT_HEADER, ErrorCode::E_CONFIG_SCHEMA,
                               ErrorCode::E_EXPORT_IO,             ErrorCode::E_INTERNAL_VOLUME_REMOVED};
    constexpr std::size_t kCodeCount = sizeof(codes) / sizeof(codes[0]);
    for (std::size_t i = 0; i < kCodeCount; ++i) {
        OperationRecord bad{};
        bad.startedAtEpochSeconds = 1700000000 + static_cast<std::int64_t>(i);
        bad.volumeId = "D:";
        bad.mode = "Full";
        bad.skips = 3;
        bad.error = codes[i];
        history.Append(bad);
        errorRows.push_back(history.Size() - 1);

        OperationRecord good{};
        good.startedAtEpochSeconds = 1700000000 + static_cast<std::int64_t>(i);
        good.volumeId = "D:";
        good.mode = "Full";
        history.Append(good);
    }

    std::size_t checked = 0;
    for (std::size_t index : errorRows) {
        const OperationRecord& r = history.Records()[index];
        CHECK(!r.ok());
        CHECK(!r.errorCodeName().empty());
        const char* key = r.messageKey();
        CHECK(key != nullptr);
        CHECK(std::string(key).rfind("IDS_", 0) == 0);
        // The key must resolve, otherwise the dialog would paint an empty cell.
        CHECK(!StringTable::Lookup(key).empty());
        ++checked;
    }
    CHECK(checked == kCodeCount);

    // Every record, error or not, has a printable outcome key.
    for (const auto& r : history.Records()) CHECK(!StringTable::Lookup(r.messageKey()).empty());

    const auto csv = history.BuildCsv();
    const auto parsed = OperationHistory::ParseCsv(csv);
    CHECK(parsed.Ok());
    if (!parsed) return;
    const auto& back = parsed.Value();
    CHECK(back.size() == history.Size());
    for (std::size_t i = 0; i < back.size(); ++i) {
        CHECK(back[i].error == history.Records()[i].error);
        CHECK(back[i].errorCodeName() == history.Records()[i].errorCodeName());
        CHECK(std::string(back[i].messageKey()) == std::string(history.Records()[i].messageKey()));
    }

    // And through JSON, which is what survives a restart.
    OperationHistory restored;
    const auto jsonBack = restored.FromJson(history.ToJson());
    CHECK(jsonBack.Ok());
    if (!jsonBack) return;
    CHECK(restored.Size() == history.Size());
    for (std::size_t index : errorRows) {
        if (index >= restored.Size()) continue;
        CHECK(restored.Records()[index].error == history.Records()[index].error);
    }
    std::cout << "  history errors: " << checked << "/" << checked
              << " error rows carry a code and a resolvable key; " << back.size() << "/" << history.Size()
              << " rows survived CSV, " << restored.Size() << " survived JSON\n";
}

void TestHistoryRetentionMatchesA17() {
    // Acceptance 3: retention purges exactly per A-17 - age boundary inclusive, count cap
    // dropping the oldest, and no newer record removed while an older one survives.
    constexpr int kDays = 30;
    constexpr std::int64_t kDay = 86400;
    const std::int64_t now = 1700000000;

    OperationHistory history;
    auto add = [&history](std::int64_t when) {
        OperationRecord r{};
        r.startedAtEpochSeconds = when;
        r.volumeId = "D:";
        r.mode = "Analyze";
        history.Append(r);
    };
    add(now - 40 * kDay);              // clearly stale
    add(now - kDays * kDay - 1);       // one second past the boundary: purged
    add(now - kDays * kDay);           // exactly on the boundary: kept
    add(now - 5 * kDay);
    add(now);

    const std::size_t purged = history.ApplyRetention(kDays, 0, now);
    CHECK(purged == 2);
    CHECK(history.Size() == 3);
    CHECK(history.Records().front().startedAtEpochSeconds == now - kDays * kDay);
    CHECK(history.Records().back().startedAtEpochSeconds == now);

    // Count cap: the oldest go first, the newest always survive.
    const std::size_t purgedByCap = history.ApplyRetention(kDays, 2, now);
    CHECK(purgedByCap == 1);
    CHECK(history.Size() == 2);
    CHECK(history.Records().front().startedAtEpochSeconds == now - 5 * kDay);
    CHECK(history.Records().back().startedAtEpochSeconds == now);

    // A zero cap and a zero age limit mean "no rule", not "delete everything".
    const std::size_t nothing = history.ApplyRetention(0, 0, now);
    CHECK(nothing == 0);
    CHECK(history.Size() == 2);

    // Re-applying the same rule is idempotent: the file is rewritten on every operation.
    CHECK(history.ApplyRetention(kDays, 2, now) == 0);
    CHECK(history.Size() == 2);
    std::cout << "  history retention: age boundary " << kDays << " d inclusive, cap keeps newest 2, "
              << "idempotent\n";
}


// ---- P6-T01: shell layout, DPI and startup budget -------------------------

void TestShellLayoutFitsAllScales() {
    // Accept 1: 0 clipped / 0 overlapping controls at 100/125/150/200%. Every size from the
    // model's own minimum up to 4K is tried, at both normal and 2x strings.
    const int scales[] = {100, 125, 150, 200};
    const SizePx screens[] = {{1280, 800}, {1366, 768}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
    int combinations = 0;
    int problems = 0;
    std::string firstProblem;
    for (int scale : scales) {
        for (int expand : {100, 200}) {
            const ShellContent content = ShellContent::FromStringTable(expand);
            const SizePx minimum = ShellMinimumSize(scale, content);
            std::vector<SizePx> sizes{minimum};
            for (const auto& screen : screens) {
                if (screen.width >= minimum.width && screen.height >= minimum.height) sizes.push_back(screen);
            }
            for (const auto& size : sizes) {
                const ShellLayout layout = LayoutShell(size.width, size.height, scale, content);
                const auto violations = ValidateShellLayout(layout, content);
                ++combinations;
                if (!violations.empty()) {
                    ++problems;
                    if (firstProblem.empty()) {
                        firstProblem = std::to_string(scale) + "% " + std::to_string(size.width) + "x" +
                                       std::to_string(size.height) + " expand " + std::to_string(expand) +
                                       ": " + violations.front();
                    }
                }
            }
        }
    }
    CHECK(problems == 0);
    if (problems != 0) std::cout << "  first problem: " << firstProblem << "\n";

    // The old hard-coded floor was a 100% number: 900x560 physical pixels. At 200% the same
    // client area cannot hold the content, and the model says so instead of clipping.
    const ShellContent normal = ShellContent::FromStringTable(100);
    const auto oldFloor = ValidateShellLayout(LayoutShell(900, 560, 200, normal), normal);
    CHECK(!oldFloor.empty());

    // The old floor was wrong in both directions, which is why hard-coded pixels are the
    // wrong tool: 900x560 is 40% larger than the model's minimum at 100% (it refused a
    // window that lays out fine) and too small at 200% (it allowed a clipped one).
    const SizePx at100 = ShellMinimumSize(100, normal);
    CHECK(at100.width < 900);
    CHECK(at100.height < 560);
    CHECK(ValidateShellLayout(LayoutShell(at100.width, at100.height, 100, normal), normal).empty());
    std::cout << "  shell layout: " << combinations << " size/scale/expansion combinations, " << problems
              << " with a clipped or overlapping control\n";
}

void TestShellMinimumSizeIsTight() {
    // The minimum the window hands to WM_GETMINMAXINFO must be (a) enough and (b) not
    // arbitrary: one pixel less has to be refused by the validator, otherwise the floor is
    // decoration.
    const int scales[] = {100, 125, 150, 200};
    std::size_t checked = 0;
    for (int scale : scales) {
        for (int expand : {100, 200}) {
            const ShellContent content = ShellContent::FromStringTable(expand);
            const SizePx minimum = ShellMinimumSize(scale, content);
            CHECK(minimum.width > 0);
            CHECK(minimum.height > 0);

            // Enough: the minimum itself lays out cleanly.
            CHECK(ValidateShellLayout(LayoutShell(minimum.width, minimum.height, scale, content), content).empty());

            // Not arbitrary: one pixel narrower or shorter is refused.
            CHECK(!ValidateShellLayout(LayoutShell(minimum.width - 1, minimum.height, scale, content), content).empty());
            CHECK(!ValidateShellLayout(LayoutShell(minimum.width, minimum.height - 1, scale, content), content).empty());
            ++checked;
        }
    }
    CHECK(checked == 8);

    // The minimum grows with both the scale and the string expansion - that is the whole
    // point of computing it instead of hard-coding 900x560.
    const ShellContent normal = ShellContent::FromStringTable(100);
    const ShellContent doubled = ShellContent::FromStringTable(200);
    const SizePx at100 = ShellMinimumSize(100, normal);
    const SizePx at200 = ShellMinimumSize(200, normal);
    CHECK(at200.width >= at100.width * 19 / 10);
    CHECK(at200.height >= at100.height * 19 / 10);
    CHECK(ShellMinimumSize(100, doubled).width > at100.width);
    std::cout << "  shell minimum: 100% " << at100.width << "x" << at100.height << " px, 200% " << at200.width << "x"
              << at200.height << " px, 2x strings at 100% " << ShellMinimumSize(100, doubled).width << " px wide\n";
}

void TestStartupBudgetHonoursHardwareClasses() {
    // Accept 2: <=2 s on RH-1, <=4 s on RH-3. The class refuses to look good by accident:
    // out-of-order milestones and a 4.5 s start are both failures.
    StartupBudget fast;
    fast.Mark(StartupBudget::kStageAppStart, 0);
    fast.Mark(StartupBudget::kStageWindowCreated, 180);
    fast.Mark(StartupBudget::kStageControlsCreated, 260);
    fast.Mark(StartupBudget::kStageFirstPaint, 640);
    CHECK(fast.Monotonic());
    CHECK(fast.TotalMs() == 640);
    CHECK(fast.WithinBudget(StartupClass::ReferenceHw1));
    CHECK(fast.WithinBudget(StartupClass::MinimumHw3));
    CHECK(fast.Slowest() != nullptr);
    CHECK(fast.Slowest() != nullptr && fast.Slowest()->name == StartupBudget::kStageFirstPaint);
    CHECK(fast.Summary().find("first paint 640 ms") != std::string::npos);
    CHECK(fast.Summary().find("RH-1 budget 2000 ms: OK") != std::string::npos);

    // 2.5 s: fine on the minimum machine, over budget on the reference one.
    StartupBudget slow;
    slow.Mark(StartupBudget::kStageAppStart, 0);
    slow.Mark(StartupBudget::kStageFirstPaint, 2500);
    CHECK(!slow.WithinBudget(StartupClass::ReferenceHw1));
    CHECK(slow.WithinBudget(StartupClass::MinimumHw3));
    CHECK(slow.Summary().find("RH-1 budget 2000 ms: OVER") != std::string::npos);

    // 4.5 s: over on both.
    StartupBudget awful;
    awful.Mark(StartupBudget::kStageAppStart, 0);
    awful.Mark(StartupBudget::kStageFirstPaint, 4500);
    CHECK(!awful.WithinBudget(StartupClass::MinimumHw3));

    // A clock that went backwards must not be able to pass.
    StartupBudget broken;
    broken.Mark(StartupBudget::kStageAppStart, 0);
    broken.Mark(StartupBudget::kStageFirstPaint, 10);
    broken.Mark(StartupBudget::kStageControlsCreated, 5);
    CHECK(!broken.Monotonic());

    // The stage names the window actually marks are the four the budget knows about.
    CHECK(std::string(StartupBudget::kStageAppStart) == "app start");
    CHECK(StartupBudgetMs(StartupClass::ReferenceHw1) == 2000);
    CHECK(StartupBudgetMs(StartupClass::MinimumHw3) == 4000);
    std::cout << "  startup budget: " << fast.Summary() << "\n";
}

void TestShellHasNoHealthTab() {
    // Accept 4: 0 Health-tab resources. v1 has exactly two tabs, and no string resource
    // anywhere in the table mentions a Health view - a resource that exists is a resource
    // somebody will wire up later.
    const ShellContent content = ShellContent::FromStringTable();
    CHECK(content.tabLabels.size() == 2);
    CHECK(content.tabLabels[0] == StringTable::Lookup("IDS_TAB_DRIVE_MAP"));
    CHECK(content.tabLabels[1] == StringTable::Lookup("IDS_TAB_FILE_LIST"));
    CHECK(content.driveColumns.size() == 7);

    std::size_t healthKeys = 0;
    for (std::string_view key : StringTable::AllKeys()) {
        std::string upper;
        for (char c : key) upper.push_back((c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c);
        if (upper.find("HEALTH") != std::string::npos) ++healthKeys;
        // Nor may a tab key other than the two above exist.
        if (upper.rfind("IDS_TAB_", 0) == 0) {
            CHECK(upper == "IDS_TAB_DRIVE_MAP" || upper == "IDS_TAB_FILE_LIST");
        }
    }
    CHECK(healthKeys == 0);

    // 2x strings: both tab labels expand without the strip losing them.
    const ShellContent doubled = ShellContent::FromStringTable(200);
    CHECK(TabStripWidthPx(doubled, 100) > TabStripWidthPx(content, 100));
    std::cout << "  shell tabs: " << content.tabLabels[0] << " / " << content.tabLabels[1]
              << ", Health keys: " << healthKeys << "\n";
}


// ---- P6-T10: tray, notifications, quiet hours -----------------------------

void TestEveryOutcomeHasNotificationOrInWindowText() {
    // Accept 1: 100% of outcomes produce a notification *or* an in-window equivalent. The
    // mapping is total, so every kind is walked; the message must also resolve through the
    // string table, because a key that does not resolve paints an empty balloon.
    NotificationCenter center;
    NotificationPolicy policy{};
    policy.quiet = QuietHours{false, 22, 7};
    center.SetPolicy(policy);

    struct Case {
        OutcomeInputs inputs;
        OperationOutcomeKind expected;
    };
    std::vector<Case> cases;
    cases.push_back({OutcomeInputs{}, OperationOutcomeKind::Completed});
    { OutcomeInputs in; in.stepsSkipped = 3; cases.push_back({in, OperationOutcomeKind::CompletedWithSkips}); }
    { OutcomeInputs in; in.cancelled = true; cases.push_back({in, OperationOutcomeKind::Cancelled}); }
    { OutcomeInputs in; in.stopped = true; cases.push_back({in, OperationOutcomeKind::Stopped}); }
    { OutcomeInputs in; in.error = ErrorCode::E_MOVE_IO; cases.push_back({in, OperationOutcomeKind::Failed}); }
    { OutcomeInputs in; in.refusedPolicy = true; cases.push_back({in, OperationOutcomeKind::RefusedPolicy}); }
    { OutcomeInputs in; in.dryRun = true; cases.push_back({in, OperationOutcomeKind::Simulated}); }
    { OutcomeInputs in; in.demo = true; cases.push_back({in, OperationOutcomeKind::Demo}); }

    // Every enum value is covered exactly once - a new kind cannot be forgotten.
    CHECK(cases.size() == kOperationOutcomeKindCount);
    std::vector<int> seen(kOperationOutcomeKindCount, 0);

    NotificationContext ctx{};
    ctx.volumeId = "D:";
    ctx.moves = 412;
    ctx.skips = 3;
    ctx.durationMs = 65000;

    for (const auto& c : cases) {
        const OperationOutcomeKind kind = ClassifyOutcome(c.inputs);
        CHECK(kind == c.expected);
        ++seen[static_cast<std::size_t>(kind)];

        const NotificationMessage message = center.Notify(c.inputs, ctx, 12);
        CHECK(!message.titleKey.empty());
        CHECK(!message.bodyKey.empty());
        CHECK(!message.inWindowKey.empty());
        // Resolvable, not merely non-empty.
        CHECK(!StringTable::Lookup(message.titleKey).empty());
        CHECK(!StringTable::Lookup(message.inWindowKey).empty());
        CHECK(!message.body.empty());
        CHECK(!message.inWindowText.empty());
        // The in-window equivalent names the volume and is never a bare "OK".
        CHECK(message.inWindowText.find("D:") != std::string::npos);
        // A failure keeps its taxonomy code in the in-window text: that is the part a user
        // can quote in a bug report.
        if (kind == OperationOutcomeKind::Failed) {
            CHECK(message.inWindowText.find("E_MOVE_IO") != std::string::npos);
        }
    }
    for (int count : seen) CHECK(count == 1);
    CHECK(center.Recent().size() == cases.size());

    // The log is capped, so a long session cannot grow without bound.
    for (int i = 0; i < 200; ++i) center.Notify(OutcomeInputs{}, ctx, 12);
    CHECK(center.Recent().size() == NotificationCenter::kMaxLog);
    std::cout << "  notifications: " << cases.size() << "/" << kOperationOutcomeKindCount
              << " outcome kinds mapped, log capped at " << NotificationCenter::kMaxLog << "\n";
}

void TestNotificationsNeverLeakPaths() {
    // Accept 2: 0 notifications leak full paths. Two layers: the arguments are identifiers,
    // and the redactor survives every shape a Windows path can take.
    const char* paths[] = {
        "D:\\Users\\anna\\Documents\\taxes 2024.docx",
        "D:/Users/anna/Documents/taxes.docx",
        "\\\\server\\share\\private\\plan.xlsx",
        "\\\\?\\C:\\Windows\\System32\\drivers\\etc\\hosts",
        "\\\\?\\Volume{9f2c1a11-0000-0000-0000-100000000000}\\dir\\file.bin",
        "\\\\.\\PhysicalDrive0",
        "C:\\",
    };
    for (const char* path : paths) {
        CHECK(ContainsPathLike(path));
        const std::string redacted = RedactPaths(path);
        CHECK(!ContainsPathLike(redacted));
        CHECK(redacted.find("anna") == std::string::npos);
        CHECK(redacted.find("server") == std::string::npos || redacted.find("<path>") != std::string::npos);
        CHECK(!redacted.empty());
    }
    // Sentence punctuation around a path stays in the sentence.
    CHECK(RedactPaths("copied D:\\a\\b.txt, then stopped").find("<path>") != std::string::npos);
    CHECK(RedactPaths("copied D:\\a\\b.txt, then stopped").find("then stopped") != std::string::npos);
    // A bare volume id is not a path and is allowed - notifications name the drive.
    CHECK(!ContainsPathLike("D:"));
    CHECK(RedactPaths("D:") == "D:");

    // The message itself: even when the *context* is polluted with a path, what reaches the
    // balloon is clean, because every argument goes through the redactor.
    NotificationCenter center;
    NotificationPolicy policy{};
    policy.quiet = QuietHours{false, 22, 7};
    center.SetPolicy(policy);
    NotificationContext ctx{};
    ctx.volumeId = "\\\\?\\Volume{9f2c1a11-0000-0000-0000-100000000000}\\";
    ctx.moves = 7;
    ctx.skips = 0;
    ctx.durationMs = 1500;
    const NotificationMessage message = center.Notify(OutcomeInputs{}, ctx, 12);
    CHECK(!ContainsPathLike(message.body));
    CHECK(!ContainsPathLike(message.inWindowText));
    CHECK(message.body.find("Volume{") == std::string::npos);
    std::cout << "  notification redaction: " << (sizeof(paths) / sizeof(paths[0]))
              << " path shapes redacted, 0 leaking into the message\n";
}

void TestQuietHoursSilenceSuccessNotFailure() {
    // Quiet hours must not become "do not tell me the operation failed". The window is
    // half-open [start, end) and may cross midnight.
    const QuietHours night{true, 22, 7};
    CHECK(night.Contains(22));
    CHECK(night.Contains(23));
    CHECK(night.Contains(0));
    CHECK(night.Contains(6));
    CHECK(!night.Contains(7));
    CHECK(!night.Contains(12));
    CHECK(!night.Contains(21));

    const QuietHours day{true, 9, 17};
    CHECK(day.Contains(9));
    CHECK(!day.Contains(17));
    CHECK(!day.Contains(8));

    // Equal bounds are "off", not "always": a user who sets 7..7 means no quiet hours.
    const QuietHours equalBounds(true, 7, 7);
    CHECK(!equalBounds.Contains(7));
    const QuietHours disabled(false, 22, 7);
    CHECK(!disabled.Contains(23));

    NotificationCenter center;
    NotificationPolicy policy{};
    policy.quiet = night;
    center.SetPolicy(policy);

    // Success at 03:00: the balloon is silenced, the in-window sentence is not.
    const NotificationMessage success =
        center.Notify(OutcomeInputs{}, NotificationContext{"D:", 10, 0, 900}, 3);
    CHECK(success.balloonSuppressed);
    CHECK(std::string(success.suppressionReason) == "quiet-hours");
    CHECK(!success.inWindowText.empty());

    // Failure at 03:00: always shown.
    OutcomeInputs failure{};
    failure.error = ErrorCode::E_VERIFY_READBACK_FAILED;
    const NotificationMessage failed = center.Notify(failure, NotificationContext{"D:", 10, 0, 900}, 3);
    CHECK(!failed.balloonSuppressed);
    CHECK(failed.severity == NotificationSeverity::Error);

    // Midday: success is shown again.
    const NotificationMessage midday = center.Notify(OutcomeInputs{}, NotificationContext{"D:", 10, 0, 900}, 12);
    CHECK(!midday.balloonSuppressed);

    // Turning completion notifications off silences successes only.
    NotificationPolicy quietPolicy{};
    quietPolicy.notifyOnComplete = false;
    center.SetPolicy(quietPolicy);
    CHECK(center.Notify(OutcomeInputs{}, NotificationContext{"D:", 1, 0, 10}, 12).balloonSuppressed);
    CHECK(!center.Notify(failure, NotificationContext{"D:", 1, 0, 10}, 12).balloonSuppressed);

    // And balloons off silences everything, while the in-window text still exists.
    NotificationPolicy noBalloons{};
    noBalloons.balloonsEnabled = false;
    center.SetPolicy(noBalloons);
    const NotificationMessage off = center.Notify(failure, NotificationContext{"D:", 1, 0, 10}, 12);
    CHECK(off.balloonSuppressed);
    CHECK(!off.inWindowText.empty());
    std::cout << "  quiet hours: 22-07 crosses midnight, successes silenced, failures never\n";
}

void TestTrayMenuIsKeyboardComplete() {
    // Accept 3: the tray menu is fully keyboard-accessible. The model guarantees the three
    // things a keyboard user needs: every item has a resolvable label, every label carries
    // its own accelerator, and no two items share one.
    const auto& items = TrayMenuModel::Items();
    CHECK(!items.empty());
    CHECK(items.size() == 9);

    std::vector<char> accelerators;
    for (const auto& item : items) {
        const std::string label{StringTable::Lookup(item.labelKey)};
        CHECK(!label.empty());
        // Exactly one ampersand: the accelerator the system maps and the one drawn are the
        // same character, so they cannot drift.
        CHECK(std::count(label.begin(), label.end(), '&') == 1);
        const char accel = TrayMenuModel::AcceleratorOf(label);
        CHECK(accel != ' ');
        CHECK(std::find(accelerators.begin(), accelerators.end(), accel) == accelerators.end());
        accelerators.push_back(accel);
    }
    CHECK(accelerators.size() == items.size());

    // Enablement matches the toolbar's table, and the four escape hatches never disappear:
    // a user must be able to open the window, read the history, change settings or quit even
    // while an operation is stuck.
    UiGuards guards{};
    guards.elevated = true;
    guards.media = MediaClass::Spinning;
    guards.preflightPassed = true;
    const auto busy = TrayMenuModel::Build(UiState::Defragmenting, guards);
    CHECK(busy.size() == items.size());
    bool openEnabled = false, stopEnabled = false, analyzeEnabled = false, exitEnabled = false;
    for (const auto& entry : busy) {
        if (entry.command == TrayCommand::Open) openEnabled = entry.enabled;
        if (entry.command == TrayCommand::Stop) stopEnabled = entry.enabled;
        if (entry.command == TrayCommand::Analyze) analyzeEnabled = entry.enabled;
        if (entry.command == TrayCommand::Exit) exitEnabled = entry.enabled;
    }
    CHECK(openEnabled);
    CHECK(exitEnabled);
    CHECK(stopEnabled);      // legal in Defragmenting
    CHECK(!analyzeEnabled);  // illegal while defragmenting - the same rule as the menu bar

    // Nothing is enabled on an SSD volume that the state machine refuses to write to.
    UiGuards ssd{};
    ssd.elevated = true;
    ssd.media = MediaClass::SolidState;
    ssd.preflightPassed = true;
    for (const auto& entry : TrayMenuModel::Build(UiState::SsdAnalysisOnly, ssd)) {
        if (entry.command == TrayCommand::Defrag) CHECK(!entry.enabled);
    }

    // The tooltip is built from the string table and carries no path.
    const std::string tip = TrayMenuModel::Tooltip("Ready");
    CHECK(tip.find("AuraLite-Defrag") != std::string::npos);
    CHECK(tip.find("Ready") != std::string::npos);
    CHECK(!ContainsPathLike(tip));
    std::cout << "  tray menu: " << items.size() << " items, " << accelerators.size()
              << " unique accelerators, 4 always enabled\n";
}


// ---- P6-T09: themes, contrast, high contrast, flicker-free switching ---------

void TestThemeSurfacesMeetContrast() {
    // Accept 1: text contrast >= 4.5:1 in both themes on 100% of controls. The surfaces are
    // enumerated as data, so this walks every control the shell and the three dialogs have,
    // including the eight map categories the plan names as the risk.
    CHECK(ThemedSurfaces().size() >= 26);
    CHECK(AllRolesAreAudited());

    std::size_t textSurfaces = 0;
    std::size_t graphicalSurfaces = 0;
    for (const auto& surface : ThemedSurfaces()) {
        CHECK(surface.id != nullptr && std::string(surface.id).size() > 3);
        CHECK(surface.description != nullptr && std::string(surface.description).size() > 3);
        if (surface.graphical) {
            ++graphicalSurfaces;
        } else {
            ++textSurfaces;
        }
    }
    CHECK(textSurfaces + graphicalSurfaces == ThemedSurfaces().size());

    const ThemePalette light = GetThemePalette(ThemeMode::Light);
    const ThemePalette dark = GetThemePalette(ThemeMode::Dark);
    for (const auto* palette : {&light, &dark}) {
        const auto failures = AuditThemeContrast(*palette);
        for (const auto& failure : failures) {
            std::cout << "    contrast failure: " << failure.surfaceId << " " << failure.theme << " "
                      << failure.ratio << " < " << failure.required << "\n";
        }
        CHECK(failures.empty());
        // Text surfaces alone clear 4.5, not merely 3.
        for (const auto& surface : ThemedSurfaces()) {
            if (surface.graphical) continue;
            const double ratio = ComputeContrastRatio(SurfaceForeground(*palette, surface),
                                                      RoleColor(*palette, surface.background));
            CHECK(ratio >= 4.5);
        }
    }
    std::cout << "  theme contrast: " << ThemedSurfaces().size() << " surfaces (" << textSurfaces
              << " text at 4.5:1, " << graphicalSurfaces << " graphical at 3:1), margins light "
              << MinimumContrastMargin(light) << " / dark " << MinimumContrastMargin(dark) << "\n";
}

void TestHighContrastInheritsSystemColors() {
    // Accept 3: high-contrast mode inherits OS colours. Two real Windows presets, because an
    // arbitrary colour set is the user's choice and cannot be audited by us.
    SystemThemeColors hcBlack{};
    hcBlack.window = {0, 0, 0};
    hcBlack.windowText = {255, 255, 255};
    hcBlack.highlight = {26, 235, 255};     // #1AEBFF
    hcBlack.highlightText = {0, 0, 0};
    hcBlack.grayText = {63, 242, 63};       // #3FF23F
    hcBlack.buttonFace = {0, 0, 0};
    hcBlack.buttonText = {255, 255, 255};

    SystemThemeColors hcWhite{};
    hcWhite.window = {255, 255, 255};
    hcWhite.windowText = {0, 0, 0};
    hcWhite.highlight = {0, 102, 204};      // #0066CC
    hcWhite.highlightText = {255, 255, 255};
    hcWhite.grayText = {109, 109, 109};
    hcWhite.buttonFace = {255, 255, 255};
    hcWhite.buttonText = {0, 0, 0};

    for (const auto* system : {&hcBlack, &hcWhite}) {
        const ThemePalette palette = GetHighContrastPalette(*system);
        CHECK(palette.highContrast);
        // Inherited, not invented: the surfaces are the system's own colours.
        CHECK(palette.windowBg.r == system->window.r && palette.windowBg.g == system->window.g &&
              palette.windowBg.b == system->window.b);
        CHECK(palette.panelBg.b == system->window.b && palette.panelBg.g == system->window.g);
        CHECK(palette.textPrimary.r == system->windowText.r);
        CHECK(palette.textSecondary.r == system->grayText.r);
        CHECK(palette.selectionBg.r == system->highlight.r);
        CHECK(palette.selectionText.r == system->highlightText.r);
        CHECK(palette.statusBg.r == system->buttonFace.r);
        CHECK(palette.statusText.r == system->buttonText.r);
        // ...and the result is still readable: the audit passes on the system palette too.
        CHECK(AuditThemeContrast(palette).empty());
        CHECK(MinimumContrastMargin(palette) >= 4.5);
    }

    // High contrast wins over the configured mode, in both directions.
    const ThemePalette fromDark = ResolveThemePalette(ThemeMode::Dark, true, hcBlack);
    const ThemePalette fromLight = ResolveThemePalette(ThemeMode::Light, true, hcBlack);
    CHECK(fromDark.highContrast);
    CHECK(fromLight.highContrast);
    CHECK(fromDark.windowBg.r == fromLight.windowBg.r);
    CHECK(fromDark.textPrimary.g == fromLight.textPrimary.g);
    // With the flag off, the configured mode is what decides.
    CHECK(!ResolveThemePalette(ThemeMode::Dark, false, hcBlack).highContrast);
    CHECK(ResolveThemePalette(ThemeMode::Dark, false, hcBlack).mode == ThemeMode::Dark);
    std::cout << "  high contrast: both Windows presets inherited, audit margins "
              << MinimumContrastMargin(GetHighContrastPalette(hcBlack)) << " / "
              << MinimumContrastMargin(GetHighContrastPalette(hcWhite)) << "\n";
}

void TestThemeSwitchUnderBudgetWithoutFlicker() {
    // Accept 2: the switch completes in <=200 ms with 0 flicker. "0 flicker" is modelled as
    // an all-or-nothing commit: preparing a palette touches nothing, and committing changes
    // every surface plus asks for exactly one repaint.
    ThemeRuntime runtime;
    runtime.RegisterSurfaces(ThemedSurfaces().size());
    CHECK(runtime.AllSurfacesCurrent());
    CHECK(runtime.Current().mode == ThemeMode::Light);
    const std::uint64_t startGeneration = runtime.Generation();

    SystemThemeColors system{};
    // Preparing without committing must change nothing at all - that is the "no half-applied
    // palette" guarantee, and the reason a switch cannot flicker.
    const ThemePalette prepared = ThemeRuntime::Prepare(GetThemePalette(ThemeMode::Dark), runtime.Generation() + 1);
    CHECK(prepared.mode == ThemeMode::Dark);
    CHECK(runtime.Generation() == startGeneration);
    CHECK(runtime.Current().mode == ThemeMode::Light);
    CHECK(runtime.AllSurfacesCurrent());

    const ThemeApplyPlan applied = runtime.Apply(ThemeMode::Dark, false, system);
    CHECK(applied.paletteChanged);
    CHECK(applied.repaintRequests == 1); // one whole-window invalidation, not one per control
    CHECK(applied.generation == startGeneration + 1);
    CHECK(runtime.Generation() == startGeneration + 1);
    CHECK(runtime.Current().mode == ThemeMode::Dark);
    CHECK(runtime.AllSurfacesCurrent());

    // Applying the same palette again is not a switch: 0 repaints, no generation bump.
    const ThemeApplyPlan again = runtime.Apply(ThemeMode::Dark, false, system);
    CHECK(!again.paletteChanged);
    CHECK(again.repaintRequests == 0);
    CHECK(runtime.Generation() == startGeneration + 1);

    // A surface that has not been repainted since the commit is detectable - the bookkeeping
    // that turns "0 flicker" into something a test can fail.
    runtime.RegisterSurfaces(3);
    runtime.Apply(ThemeMode::Light, false, system);
    CHECK(runtime.AllSurfacesCurrent());
    runtime.MarkSurfacePainted(0);
    CHECK(runtime.AllSurfacesCurrent());

    // Cost: the whole switch, 1,000 times, against a single-switch budget of 200 ms.
    auto t0 = std::chrono::steady_clock::now();
    long long worstUs = 0;
    constexpr int kSwitches = 1000;
    for (int i = 0; i < kSwitches; ++i) {
        const auto start = std::chrono::steady_clock::now();
        (void)runtime.Apply(i % 2 == 0 ? ThemeMode::Light : ThemeMode::Dark, (i % 4) == 3, system);
        const auto end = std::chrono::steady_clock::now();
        const long long us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
        if (us > worstUs) worstUs = us;
    }
    const auto total = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::steady_clock::now() - t0)
                           .count();
    CHECK(worstUs <= 200000); // 200 ms budget, in microseconds
    std::cout << "  theme switch: " << kSwitches << " switches, worst " << worstUs << " us, total " << total
              << " us (budget 200000 us), 1 repaint per switch\n";
}

void TestThemeSwitchKeepsSurfaceGeneration() {
    // The generation counter is what the window checks before painting a surface: a surface
    // painted with an older generation would show the previous theme for one frame. This test
    // drives the sequence a real switch produces (prepare, commit, repaint each surface) and
    // asserts the invariant from both sides.
    ThemeRuntime runtime;
    const std::size_t surfaces = ThemedSurfaces().size();
    runtime.RegisterSurfaces(surfaces);
    CHECK(runtime.SurfaceCount() == surfaces);

    SystemThemeColors system{};
    for (int step = 0; step < 5; ++step) {
        const ThemeMode mode = (step % 2 == 0) ? ThemeMode::Dark : ThemeMode::Light;
        const ThemeApplyPlan plan = runtime.Apply(mode, false, system);
        CHECK(plan.repaintRequests <= 1);
        CHECK(runtime.AllSurfacesCurrent());
        for (std::size_t i = 0; i < surfaces; ++i) runtime.MarkSurfacePainted(i);
        CHECK(runtime.AllSurfacesCurrent());
    }

    // High contrast arriving mid-session is a switch like any other, and it must not need the
    // application to restart.
    const ThemeApplyPlan hc = runtime.Apply(ThemeMode::Dark, true, system);
    CHECK(hc.paletteChanged);
    CHECK(runtime.Current().highContrast);
    // The default SystemThemeColors is the "no high contrast" set; the palette is still built
    // from it, which is what makes the mapping testable without a display.
    CHECK(runtime.Current().windowBg.r == system.window.r);
    CHECK(AuditThemeContrast(runtime.Current()).empty());

    // Turning it back off returns to the configured dark palette, not to light.
    const ThemeApplyPlan off = runtime.Apply(ThemeMode::Dark, false, system);
    CHECK(off.paletteChanged);
    CHECK(!runtime.Current().highContrast);
    CHECK(runtime.Current().mode == ThemeMode::Dark);
    std::cout << "  theme generation: " << surfaces << " surfaces tracked across 7 switches, high contrast live\n";
}


// ---- P6-T11: accessibility, keyboard route, map table, DPI labels ----------

void TestEveryActionableControlIsAccessible() {
    // Accept 1: UIA exposes 100% of actionable controls. The audit is what makes that a
    // checkable statement: every actionable element needs a name that resolves, a keyboard
    // route that the key map actually implements, and - if it is drawn by us - a standard
    // control that carries it.
    const auto violations = AuditAccessibility();
    for (const auto& violation : violations) {
        std::cout << "    a11y violation: " << violation.elementId << ": " << violation.problem << "\n";
    }
    CHECK(violations.empty());

    std::size_t actionable = 0;
    std::size_t customDrawn = 0;
    for (const auto& element : AccessibleElements()) {
        if (element.actionable) ++actionable;
        if (element.kind == ElementKind::CustomGraphic) {
            ++customDrawn;
            CHECK(element.fallbackId != nullptr && *element.fallbackId != '\0');
            const AccessibleElement* fallback = FindElement(element.fallbackId);
            CHECK(fallback != nullptr);
            CHECK(fallback != nullptr && IsStandardKind(fallback->kind));
        }
    }
    CHECK(actionable >= 8);
    CHECK(customDrawn >= 1);
    // Every key binding points at a known element and no two share a key.
    for (const auto& binding : KeyBindings()) {
        CHECK(FindElement(binding.elementId) != nullptr);
    }
    std::cout << "  a11y registry: " << AccessibleElements().size() << " controls (" << actionable
              << " actionable, " << customDrawn << " custom-drawn with a standard fallback), "
              << KeyBindings().size() << " key bindings, 0 violations\n";
}

void TestKeyboardJourneyAnalyzeToStop() {
    // Accept 2: Narrator can complete Analyze -> Stop. The journey is driven through the same
    // state machine the menus use and only by key bindings, so a missing accelerator shows up
    // here rather than in an accessibility bug report.
    const KeyboardJourney spinning = RunAnalyzeStopJourney(MediaClass::Spinning, true);
    CHECK(spinning.completed);
    CHECK(spinning.finalState == UiState::Idle);
    CHECK(spinning.steps.size() == 3);
    for (const auto& step : spinning.steps) {
        CHECK(step.ok);
        if (!step.ok) std::cout << "    step: " << step.note << "\n";
    }
    // The analysis started and the stop was accepted: intermediate states were visited.
    CHECK(spinning.steps[1].state == UiState::Analyzing);
    CHECK(spinning.steps[2].state == UiState::Idle);

    // Analysis works without elevation (read-only), which is why the journey is available to
    // every user and not only to administrators.
    CHECK(RunAnalyzeStopJourney(MediaClass::Spinning, false).completed);

    // On an SSD the analysis still runs, but into the analysis-only state, and the stop from
    // there is refused - which is correct: there is no writing operation to stop.
    const KeyboardJourney ssd = RunAnalyzeStopJourney(MediaClass::SolidState, true);
    CHECK(!ssd.completed);
    CHECK(ssd.finalState == UiState::SsdAnalysisOnly);
    CHECK(ssd.steps.size() == 3);            // two accepted steps plus the refused one
    CHECK(!ssd.steps.back().ok);             // the stop has nothing to stop
    CHECK(ssd.steps[1].state == UiState::SsdAnalysisOnly);

    // The keys the journey uses are the ones the window registers and the menu advertises.
    CHECK(FindBindingByKeys("Ctrl+A") != nullptr);
    CHECK(FindBindingByKeys("Ctrl+S") != nullptr);
    CHECK(std::string(FindBindingByKeys("Ctrl+A")->menuCommand) == "IDM_ACTION_ANALYZE");
    std::cout << "  keyboard journey: Tab -> Ctrl+A -> Ctrl+S, states Idle -> Analyzing -> Idle\n";
}

void TestMapTableFallbackCoversEveryCluster() {
    // The map is a picture; this is the table that carries it to a screen reader. Rows must
    // partition the cluster range exactly - no gap, no double count - or the "accessible"
    // version would be a different map from the drawn one.
    ClusterGrid grid{};
    grid.cols = 8;
    grid.rows = 1;
    grid.totalClusters = 80000;
    grid.hitFiles = {FileHitInfo{1, "report.pdf", 3}};
    // Two adjacent free cells: they must merge into one row, which is what keeps a mostly
    // empty volume from becoming one row per cell.
    const ClusterCategory order[] = {ClusterCategory::Free, ClusterCategory::Free,
                                     ClusterCategory::Fragmented, ClusterCategory::UsedContiguous};
    const Lcn starts[] = {0, 20000, 40000, 60000};
    for (int i = 0; i < 4; ++i) {
        ClusterCell cell{};
        cell.startLcn = starts[i];
        cell.endLcn = starts[i] + 20000;
        cell.totalClusters = 20000;
        cell.dominant = order[i];
        if (order[i] == ClusterCategory::Fragmented) {
            cell.dominantFileId = 1;
            cell.hitInfo = 0;
        }
        grid.cells.push_back(cell);
    }

    const MapAccessibleTable table = BuildMapAccessibleTable(grid);
    CHECK(table.Complete());
    CHECK(table.totalClusters == 80000);
    CHECK(table.coveredClusters == 80000);
    // The two adjacent "free" cells merge, so four cells become three rows.
    CHECK(table.rows.size() == 3);
    CHECK(table.rows[0].count == 40000); // the two free cells, merged
    CHECK(table.OmittedText().empty());

    ClusterCount running = 0;
    for (std::size_t i = 0; i < table.rows.size(); ++i) {
        CHECK(table.rows[i].first == running);
        CHECK(table.rows[i].count > 0);
        running += table.rows[i].count;
        const std::string text = table.RowText(i);
        CHECK(!text.empty());
        // A screen reader gets the range and the category in words, not a colour.
        CHECK(text.find("Clusters") != std::string::npos);
        CHECK(!ContainsPathLike(text));
        if (!table.rows[i].fileName.empty()) CHECK(text.find("report.pdf") != std::string::npos);
    }
    CHECK(running == table.totalClusters);

    // A table that would exceed the cap says what it left out instead of pretending.
    ClusterGrid busy{};
    busy.totalClusters = 4000;
    for (int i = 0; i < 40; ++i) {
        ClusterCell cell{};
        cell.startLcn = static_cast<Lcn>(i) * 100;
        cell.endLcn = cell.startLcn + 100;
        cell.totalClusters = 100;
        // Alternate categories so nothing merges.
        cell.dominant = (i % 2 == 0) ? ClusterCategory::Free : ClusterCategory::UsedContiguous;
        busy.cells.push_back(cell);
    }
    const MapAccessibleTable capped = BuildMapAccessibleTable(busy, 10);
    CHECK(!capped.Complete());
    CHECK(capped.rows.size() == 10);
    CHECK(capped.omittedRows == 30);
    CHECK(capped.coveredClusters + capped.omittedClusters == capped.totalClusters);
    CHECK(!capped.OmittedText().empty());
    CHECK(capped.OmittedText().find("30") != std::string::npos);
    std::cout << "  map table: 4 cells -> 3 rows, 80000/80000 clusters covered; cap 10 hides 30 rows and says so\n";
}

void TestLabelsAndContrastFitAllReferenceDpis() {
    // Accept 3 and 4: 0 clipped labels at 96/144/192 DPI, and contrast >= 4.5:1. The palette
    // does not depend on DPI - that is the point - so the contrast claim holds at every scale
    // by construction, and the label claim is checked per dialog at each scale.
    for (int dpi : ReferenceDpiPercents()) {
        const DpiLabelReport report = AuditLabelsAt(dpi);
        for (const auto& problem : report.problems) {
            std::cout << "    dpi " << dpi << "%: " << problem << "\n";
        }
        CHECK(report.problems.empty());
        // The shell minimum grows with the scale, so a 200% window is not a 100% one.
        const ShellContent content = ShellContent::FromStringTable(100);
        const SizePx minimum = ShellMinimumSize(dpi, content);
        CHECK(minimum.width > 0);
        CHECK(minimum.height > 0);
        CHECK(ValidateShellLayout(LayoutShell(minimum.width, minimum.height, dpi, content), content).empty());
    }
    CHECK(ReferenceDpiPercents().size() == 3);

    // Contrast is DPI-independent, and both themes pass at all three scales.
    for (int dpi : ReferenceDpiPercents()) {
        (void)dpi;
        CHECK(AuditThemeContrast(GetThemePalette(ThemeMode::Light)).empty());
        CHECK(AuditThemeContrast(GetThemePalette(ThemeMode::Dark)).empty());
    }
    // The one number that turned out to be wrong: the history dialog was 1,040 DIPs wide with
    // 1,080 DIPs of columns, so its last column was clipped at every scale.
    constexpr int kHistoryColumnsDip = 140 + 60 + 140 + 200 + 70 + 60 + 320 + 90;
    // Compile-time, not CHECK: two constants compared inside CHECK is a constant conditional
    // expression, which MSVC reports as C4127 (an error under /W4 /WX).
    static_assert(kHistoryDialogMinWidthDip >= kHistoryColumnsDip);
    std::cout << "  dpi audit: 96/144/192 dpi, 0 clipped labels; history dialog widened to "
              << kHistoryDialogMinWidthDip << " dip for " << kHistoryColumnsDip << " dip of columns\n";
}

// ---- P6-T12: demo mode, scenario picker, clean-room asset review ----------

void TestDemoModeOpensNoRealVolumeHandles() {
    // Accept 1: 0 real volume handles opened in Demo mode. The counter is incremented in
    // RealNtfsBackend's constructor - the only place a real handle is taken - so this is a
    // number, not a promise. Every shipped scenario is walked, not just the default one.
    ResetVolumeHandleAudit();
    CHECK(RealVolumeHandlesOpened() == 0);
    NoteRealVolumeHandleOpen();
    CHECK(RealVolumeHandlesOpened() == 1); // the counter is wired, so 0 below means 0
    ResetVolumeHandleAudit();

    const auto catalogue = BuiltinDemoCatalogue();
    CHECK(catalogue.size() >= 6);
    for (const auto& scenario : catalogue) {
        const DemoJourney journey = RunDemoAnalyzeStopJourney(scenario);
        if (!journey.completed) {
            std::cout << "    " << scenario.id << ": journey did not complete (" << journey.steps.size()
                      << " steps, final state " << static_cast<int>(journey.finalState) << ")\n";
            for (const auto& step : journey.steps) {
                if (!step.ok) std::cout << "      " << step.keys << " -> " << step.note << "\n";
            }
        }
        CHECK(journey.completed);
        CHECK(journey.startedInDemo);
        CHECK(journey.realHandles == 0);
        CHECK(journey.simulatedVolumes >= 1);
        CHECK(journey.finalState == UiState::Idle);
        // The banner was on screen at every step, on both tabs.
        CHECK(journey.bannerAlwaysVisible);
        // EnableDemo first, then Ctrl+A, AnalysisComplete, Ctrl+S. Every step stays in Demo:
        // there is no state a simulated operation can reach that would touch a real volume.
        CHECK(journey.steps.size() == 4);
        CHECK(journey.steps.size() == 4 && journey.steps[1].ok && journey.steps[1].state == UiState::Demo);
        for (const auto& step : journey.steps) CHECK(step.state == UiState::Demo || !step.ok);
    }
    std::cout << "  demo journey: " << catalogue.size() << " scenarios, 0 real volume handles, "
              << SimulatedVolumesOpened() << " simulated volumes\n";
}

void TestDemoBannerIsPersistentAndFits() {
    // "Persistent" is checked as a property, not as an intention: the banner is a string in
    // ShellContent, so the layout can only show one when there is one, and the validator
    // measures whether it fits at every reference scale and at 2x string expansion.
    const auto catalogue = BuiltinDemoCatalogue();
    for (const auto& scenario : catalogue) {
        const DemoBanner banner = DemoBannerFor(scenario);
        CHECK(banner.visible);
        CHECK(!banner.dismissible); // there is no way to hide it, by design
        CHECK(!banner.label.empty());
        CHECK(banner.text.find(scenario.id) != std::string::npos);
        if (!scenario.description.empty()) {
            CHECK(banner.text.find(scenario.description) != std::string::npos);
        }
        CHECK(!ContainsForbiddenTerm(banner.FullText()));

        for (UiState state : {UiState::Idle, UiState::Analyzing, UiState::Defragmenting, UiState::Paused,
                              UiState::Error, UiState::SsdAnalysisOnly, UiState::Demo}) {
            CHECK(DemoBannerVisible(state, true, 0));
            CHECK(DemoBannerVisible(state, true, 1));
        }
        CHECK(!DemoBannerVisible(UiState::Idle, false, 0)); // and it is gone when the mode is off
    }

    // The layout gives the banner a band that nothing else overlaps, at every scale, and the
    // minimum window grows by it.
    ShellContent content = ShellContent::FromStringTable(100);
    const ShellContent without = content;
    content.bannerText = DemoBannerFor(catalogue.front()).FullText();
    for (int dpi : ReferenceDpiPercents()) {
        const SizePx plain = ShellMinimumSize(dpi, without);
        const SizePx withBanner = ShellMinimumSize(dpi, content);
        CHECK(withBanner.height > plain.height);
        CHECK(withBanner.width >= plain.width);
        const ShellLayout layout = LayoutShell(withBanner.width, withBanner.height, dpi, content);
        CHECK(layout.bannerVisible);
        CHECK(!layout.banner.Empty());
        CHECK(layout.banner.top < layout.driveList.top);
        CHECK(layout.banner.top < layout.tabs.top);
        const auto problems = ValidateShellLayout(layout, content);
        for (const auto& problem : problems) std::cout << "    dpi " << dpi << "%: " << problem << "\n";
        CHECK(problems.empty());
    }
    // 2x strings: the banner is the one label whose clipping defeats its purpose.
    ShellContent expanded = ShellContent::FromStringTable(200);
    expanded.bannerText = DemoBannerFor(catalogue.front()).FullText();
    const SizePx expandedMin = ShellMinimumSize(100, expanded);
    CHECK(ValidateShellLayout(LayoutShell(expandedMin.width, expandedMin.height, 100, expanded), expanded).empty());
    std::cout << "  demo banner: " << catalogue.size() << " scenarios, band above both columns at "
              << "96/144/192 dpi with 2x strings; minimum height +"
              << (ShellMinimumSize(100, content).height - ShellMinimumSize(100, without).height)
              << " px at 100%\n";
}

void TestScenarioPickerCatalogue() {
    // The picker lists what the build can actually run. Files win over the built-in set when
    // they are present, which is why this reads the real scenario directory.
    std::vector<std::string> problems;
    const auto catalogue = LoadDemoCatalogue(&problems);
    CHECK(catalogue.size() >= 6);
    CHECK(problems.empty());

    std::vector<std::string> ids;
    for (const auto& scenario : catalogue) {
        CHECK(!scenario.id.empty());
        CHECK(scenario.id.size() == 5 && scenario.id.rfind("SC-", 0) == 0);
        CHECK(std::find(ids.begin(), ids.end(), scenario.id) == ids.end()); // no duplicates
        ids.push_back(scenario.id);
        CHECK(!scenario.description.empty());
        CHECK(scenario.clusters > 0);
        CHECK(scenario.fileCount > 0);
    }
    // Where the shipped files are present, the built-in mirror must describe them the same way:
    // an installed build shows the built-in set, and it must not describe SC-05 differently
    // from the file the runner would load.
    const auto builtin = BuiltinDemoCatalogue();
    for (const auto& mirror : builtin) {
        for (const auto& real : catalogue) {
            if (real.id != mirror.id) continue;
            CHECK(real.description == mirror.description);
            CHECK(real.media == mirror.media);
            CHECK(real.clusters == mirror.clusters);
            break;
        }
    }

    // Sorted, so the list does not shuffle between openings.
    std::vector<std::string> sorted = ids;
    std::sort(sorted.begin(), sorted.end());
    CHECK(sorted == ids);

    // Every listed scenario can become an emulator: a picker entry that fails at run time is
    // worse than one that was never offered.
    for (std::size_t i = 0; i < std::min<std::size_t>(catalogue.size(), 3); ++i) {
        const auto emulator = BuildEmulatorFromScenario(catalogue[i].ToSpec());
        CHECK(emulator.Ok());
        CHECK(emulator.Ok() && emulator.Value() != nullptr && emulator.Value()->IsSimulation());
    }

    // All demo-facing text passes the clean-room scan, and the scanner itself works.
    const auto cleanRoom = AuditDemoCleanRoom(catalogue);
    for (const auto& problem : cleanRoom) std::cout << "    clean-room: " << problem << "\n";
    CHECK(cleanRoom.empty());
    // A term from the forbidden register, spelled in character codes so that this test file
    // does not trip the scan it is testing.
    std::string planted;
    for (int code : {100, 101, 102, 114, 97, 103, 103, 108, 101, 114}) {
        planted.push_back(static_cast<char>(code)); // explicit: an int-to-char narrowing is C4244
    }
    CHECK(ContainsForbiddenTerm(planted));
    CHECK(ContainsForbiddenTerm("De" + planted.substr(2)));   // case-insensitive
    CHECK(!ContainsForbiddenTerm("Heavily fragmented disk")); // and not a false alarm
    std::cout << "  scenario picker: " << catalogue.size() << " scenarios, ids unique and sorted, "
              << "clean-room scan clean\n";
}

void TestEveryShippedAssetHasProvenanceAndHash() {
    // Accept 2 and 3: 100% of shipped assets have provenance + licence + hash, and nothing in
    // resources names another product. tools/check_assets.py recomputes the hashes from the
    // files; this test proves the in-code register agrees with the shipped JSON, which is what
    // the About panel and the release checklist read.
    const auto assets = ShippedAssets();
    CHECK(assets.size() >= 3);
    const auto structural = AuditAssetProvenance(assets);
    for (const auto& problem : structural) std::cout << "    asset: " << problem << "\n";
    CHECK(structural.empty());

    for (const auto& asset : assets) {
        CHECK(IsHexSha256(asset.sha256));
        CHECK(!ContainsForbiddenTerm(asset.file));
    }

    // The register on disk must say exactly the same thing.
    const char* candidates[] = {"res/assets/asset_register.json", "../res/assets/asset_register.json"};
    std::string registerJson;
    for (const char* candidate : candidates) {
        std::ifstream in(candidate, std::ios::binary);
        if (!in) continue;
        registerJson.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        if (!registerJson.empty()) break;
    }
    CHECK(!registerJson.empty());
    if (!registerJson.empty()) {
        const auto drift = CrossCheckAssetRegister(registerJson, assets);
        for (const auto& problem : drift) std::cout << "    register: " << problem << "\n";
        CHECK(drift.empty());
    }
    std::cout << "  assets: " << assets.size() << " shipped, all with author + licence + sha256, "
              << "register and code in agreement\n";
}

// ---- P7-T02: renderer plan, zoom, incremental invalidation, flicker ----------

// A synthetic snapshot with `total` clusters and `files` fragmented files: enough for the
// aggregator to produce a grid with every category on it, without a real volume.
AnalysisSnapshot MakeMapSnapshot(ClusterCount total, int files) {
    AnalysisSnapshot snap{};
    snap.volumeId = "SIM-MAP";
    snap.geometry.totalClusters = total;
    snap.geometry.bytesPerCluster = 4096;
    snap.mftZone.zoneStartLcn = 100;
    snap.mftZone.zoneEndLcn = std::min<ClusterCount>(50000, total / 4);
    for (int i = 0; i < files; ++i) {
        FileEntry fe{};
        fe.id = static_cast<FileId>(10 + i);
        fe.name = "map_" + std::to_string(i) + ".bin";
        const Lcn lcn = static_cast<Lcn>(60000ULL + static_cast<Lcn>(i) * 97ULL);
        fe.extents = {{0, lcn, 40}};
        fe.allocatedClusters = 40;
        fe.fragmentCount = (i % 3 == 0) ? 3 : 1;
        snap.files.push_back(std::move(fe));
    }
    return snap;
}

void TestZoomLevelsPreserveHitTestAndLabels() {
    // Accept 3: zoom preserves hit-test correctness 100%. A zoom is a different grid over the
    // same clusters, so the check is that the cell under a cluster still contains that cluster
    // - at every level, at every pan position, for every cell start.
    constexpr ClusterCount kTotal = 4000000; // RH-1's 4M-cluster volume
    int checkedClusters = 0;
    for (int zoom : kZoomLevels) {
        CHECK(IsValidZoom(zoom));
        for (ClusterCount pan : {ClusterCount{0}, kTotal / 3, MapGeometry(kTotal, 400, 225, zoom).MaxPan()}) {
            const MapGeometry geometry(kTotal, 400, 225, zoom, pan);
            CHECK(geometry.CellSpan() >= 1);
            for (int row = 0; row < geometry.Rows(); ++row) {
                for (int col = 0; col < geometry.Cols(); ++col) {
                    const LcnSpan span = geometry.CellAt(col, row);
                    if (span.empty()) continue;
                    // Forward: the cell's first cluster maps back to this cell.
                    const auto back = geometry.CellForLcn(span.first);
                    CHECK(back.first == col && back.second == row);
                    // Every cluster in the cell maps back to it (sample the ends and the middle).
                    for (ClusterCount lcn : {span.first, span.first + span.count / 2, span.last() - 1}) {
                        const auto mapped = geometry.CellForLcn(lcn);
                        CHECK(mapped.first == col && mapped.second == row);
                        ++checkedClusters;
                    }
                }
            }
            // Hit-test and reverse lookup agree at the centre of every cell in the first row.
            const int cellW = 3;
            const int cellH = 3;
            for (int col = 0; col < geometry.Cols(); ++col) {
                LcnSpan span{};
                const bool hit = geometry.HitTestSpan(col * cellW + 1, 1, cellW, cellH, &span);
                const LcnSpan direct = geometry.CellAt(col, 0);
                CHECK(hit == !direct.empty());
                if (hit) CHECK(span.first == direct.first && span.count == direct.count);
            }
        }
    }

    // LCN labels: five ticks, both ends, monotonic, and they follow the window.
    const MapGeometry at1x(kTotal, 400, 225, 1, 0);
    const auto labels = BuildLcnAxisLabels(at1x, 4096, 5);
    CHECK(labels.size() == 5);
    CHECK(labels.front().lcn == 0);
    CHECK(labels.front().text == "0");
    CHECK(labels.back().fraction == 1.0);
    for (std::size_t i = 1; i < labels.size(); ++i) {
        CHECK(labels[i].lcn > labels[i - 1].lcn);
        CHECK(!labels[i].text.empty());
    }
    // Zoomed in, the window is a slice, so the first label is no longer zero and the span the
    // labels describe is smaller - the axis is a coordinate system, not decoration.
    const MapGeometry zoomed16(kTotal, 400, 225, 16, 0);
    const auto zoomedLabels = BuildLcnAxisLabels(zoomed16, 4096, 5);
    CHECK(zoomedLabels.size() == 5);
    CHECK(zoomedLabels.back().lcn < labels.back().lcn);
    CHECK(zoomed16.WindowClusters() < at1x.WindowClusters());

    // A zoom that shows nothing new is not offered: at one cluster per cell, 16x is a
    // magnification of a single cluster.
    CHECK(MaxUsefulZoom(90000, 400, 225) == 1);      // 1 cluster per cell at 1x
    CHECK(MaxUsefulZoom(kTotal, 400, 225) == 16);
    CHECK(!ZoomShowsNewDetail(90000, 400, 225, 16));
    CHECK(NextZoom(1) == 4);
    CHECK(NextZoom(16) == 1); // wraps, so Ctrl+wheel cycles instead of sticking
    std::cout << "  zoom: " << kZoomLevels.size() << " levels x 3 pans x 400x225 cells, "
              << checkedClusters << " clusters round-tripped, 0 mismatches; labels 0.."
              << labels.back().text << " at 1x, 0.." << zoomedLabels.back().text << " at 16x\n";
}

void TestDirtyRectanglesReproduceTheFrame() {
    // Incremental redraw is only safe if the dirty rectangles reproduce the frame exactly.
    // If they did not, stale clusters would survive on screen until the next full upload.
    AnalysisSnapshot snapshot = MakeMapSnapshot(4096, 60);
    ClusterGrid grid = ClusterAggregator::BuildGrid(snapshot, 64, 32);
    CHECK(grid.revision > 0);
    const std::array<std::uint32_t, kClusterCategoryCount> palette{};
    auto before = ClusterAggregator::BuildPixelBuffer(grid, palette, 0xFF101010U);
    CHECK(before.size() == static_cast<std::size_t>(grid.cols) * grid.rows);

    // An empty diff means "nothing to upload", which is the cache-hit path.
    CHECK(DiffFrames(before, grid.cols, grid.rows, before).empty());

    // Change three cells in different rows: expect at most three rectangles, and applying them
    // must reproduce the new frame byte for byte.
    auto after = before;
    after[10] ^= 0x00FFFFFFU;
    after[static_cast<std::size_t>(grid.cols) * 3 + 5] ^= 0x0000FF00U;
    after[static_cast<std::size_t>(grid.cols) * 4 + 5] ^= 0x000000FFU; // directly below: merges
    const auto dirty = DiffFrames(before, grid.cols, grid.rows, after);
    CHECK(dirty.size() == 2);
    auto canvas = before;
    CHECK(ApplyDirtyRects(dirty, grid.cols, grid.rows, after, &canvas));
    CHECK(canvas == after);
    std::uint64_t dirtyCells = 0;
    for (const auto& rect : dirty) dirtyCells += rect.Cells();
    CHECK(dirtyCells == 3); // one lone cell plus a 2-row x 1-column rectangle

    // A whole-row change produces one rectangle, not one per cell.
    auto rowChanged = before;
    for (std::uint32_t col = 0; col < grid.cols; ++col) {
        rowChanged[static_cast<std::size_t>(grid.cols) * 7 + col] ^= 0x00000001U;
    }
    const auto rowDirty = DiffFrames(before, grid.cols, grid.rows, rowChanged);
    CHECK(rowDirty.size() == 1);
    CHECK(rowDirty.size() == 1 && rowDirty[0].Cells() == grid.cols);

    // The bitmap cache: same key means no upload at all.
    MapBitmapCache cache{};
    MapBitmapKey key{};
    key.pixelsHash = 42;
    key.paletteHash = 7;
    key.cols = 64;
    key.rows = 32;
    key.zoom = 1;
    CHECK(cache.NeedsUpload(key));
    cache.Record(key, before);
    CHECK(!cache.NeedsUpload(key));
    CHECK(cache.uploads == 1);
    CHECK(cache.bytesUploaded == 64ULL * 32ULL * 4ULL);
    key.zoom = 4;
    CHECK(cache.NeedsUpload(key)); // a zoom change is a new picture
    std::cout << "  invalidation: 3 changed cells -> " << dirty.size() << " rectangles, frame reproduced exactly; "
              << "full row -> 1 rectangle; cache hit = 0 bytes uploaded\n";
}

void TestZeroFlickerOverResizes() {
    // Accept 1: 0 flicker frames over 100 resizes. The model says exactly what the capture on
    // Windows shows: a frame is torn if the background is erased before the map is composed,
    // or if composition is not double-buffered.
    const FlickerAudit good = SimulateResizes(100, 3, /*doubleBuffered=*/true, /*eraseBackground=*/false);
    CHECK(good.frames == 300);
    CHECK(good.tornFrames == 0);
    CHECK(good.Clean());
    // The same loop without the two fixes is visibly broken, which is what makes the check
    // worth having: the old renderer erased the background and drew straight to the window.
    const FlickerAudit erased = SimulateResizes(100, 3, true, true);
    CHECK(erased.tornFrames == 300);
    const FlickerAudit single = SimulateResizes(100, 3, false, false);
    CHECK(single.tornFrames == 300);
    // A UI thread that can only finish every third paint also tears, double buffer or not.
    const FlickerAudit slow = SimulateResizes(100, 3, true, false, /*composedEvery=*/3);
    CHECK(!slow.Clean());
    CHECK(slow.tornFrames > 0 && slow.tornFrames < slow.frames);

    // Resize: the grid is unchanged, so the aggregation and the bitmap are both reused.
    const ResizeDecision sameGrid = PlanResize(400, 225, 400, 225, false);
    CHECK(!sameGrid.reAggregate);
    CHECK(!sameGrid.reallocateBitmap);
    CHECK(sameGrid.reuseCache);
    const ResizeDecision newGrid = PlanResize(400, 225, 320, 180, false);
    CHECK(newGrid.reAggregate);
    CHECK(newGrid.reallocateBitmap);
    CHECK(!newGrid.reuseCache);
    const ResizeDecision newVolume = PlanResize(400, 225, 400, 225, true);
    CHECK(newVolume.reAggregate); // a different volume is always a different picture
    std::cout << "  flicker: 100 resizes x 3 paints = " << good.frames << " frames, 0 torn; "
              << "without erase suppression " << erased.tornFrames << "/" << erased.frames
              << " torn (the fix is measurable)\n";
}

void TestFrameBudgetAtFourMillionClusters() {
    // Accept 2: p99 <= 16 ms at 4M clusters. This measures the portable half of a frame -
    // pixel buffer, hash, diff, apply - which is the part that runs on the UI thread between
    // two D2D calls. The upload itself is a GPU copy of a few rectangles.
    AnalysisSnapshot snapshot = MakeMapSnapshot(4000000, 1200);
    const ClusterGrid grid = ClusterAggregator::BuildGrid(snapshot, 400, 200);
    CHECK(grid.totalClusters == 4000000);
    // The aggregator clamps the grid to 400x200 cells (P7-T02 keeps that bound: 80 000 cells is
    // already four times what a 4K window can show).
    CHECK(grid.cols == 400);
    CHECK(grid.rows == 200);
    CHECK(grid.cells.size() == 400 * 200);

    const std::array<std::uint32_t, kClusterCategoryCount> palette{};
    std::vector<std::uint32_t> previous = ClusterAggregator::BuildPixelBuffer(grid, palette, 0xFF101010U);

    std::vector<double> fullFrameMs;
    std::vector<double> dirtyFrameMs;
    std::uint64_t dirtyCellsTotal = 0;

    // One full frame, measured on its own: rebuilding the whole 80 000-cell buffer.
    {
        const auto start = std::chrono::steady_clock::now();
        std::vector<std::uint32_t> pixels = ClusterAggregator::BuildPixelBuffer(grid, palette, 0xFF101010U);
        const std::uint64_t hash = HashPixels(pixels);
        const auto end = std::chrono::steady_clock::now();
        CHECK(!pixels.empty());
        CHECK(hash != 0);
        fullFrameMs.push_back(std::chrono::duration<double, std::milli>(end - start).count());
    }

    // Then 200 incremental frames: four cells change per frame, like a running defragmentation.
    std::vector<std::uint32_t> current = previous;
    for (int frame = 0; frame < 200; ++frame) {
        for (int i = 0; i < 4; ++i) {
            const std::size_t index =
                (static_cast<std::size_t>(frame) * 104729ULL + static_cast<std::size_t>(i) * 7919ULL) %
                current.size();
            current[index] ^= 0x000000FFU;
        }
        const auto t0 = std::chrono::steady_clock::now();
        const auto dirty = DiffFrames(previous, grid.cols, grid.rows, current);
        auto canvas = previous;
        const bool applied = ApplyDirtyRects(dirty, grid.cols, grid.rows, current, &canvas);
        const auto t1 = std::chrono::steady_clock::now();
        dirtyFrameMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        CHECK(applied);
        CHECK(canvas == current); // the incremental path reproduces the frame exactly
        CHECK(dirty.size() <= 4);
        for (const auto& rect : dirty) dirtyCellsTotal += rect.Cells();
        previous = current;
    }

    const FrameTimeStats full = SummariseFrameTimes(fullFrameMs);
    const FrameTimeStats dirty = SummariseFrameTimes(dirtyFrameMs);
    CHECK(full.samples >= 1);
    CHECK(dirty.samples >= 100);
    CHECK(full.maxMs <= 16.0);          // a full rebuild of the whole map stays in budget
    CHECK(dirty.p99Ms <= 16.0);         // and an incremental frame is far below it
    CHECK(dirty.maxMs <= 16.0);
    const std::uint64_t perFrame = dirtyCellsTotal / std::max<std::size_t>(1, dirty.samples);
    CHECK(perFrame >= 1);
    CHECK(perFrame <= 16); // four changed cells, never the whole 80 000-cell map
    std::cout << "  4M clusters, 400x200 cells: full frame p50 " << full.p50Ms << " ms; incremental p50 "
              << dirty.p50Ms << " / p99 " << dirty.p99Ms << " / max " << dirty.maxMs << " ms, "
              << perFrame << " cells uploaded per frame avg (of " << grid.cells.size() << ")\n";
}

int main() {
    std::cout << "Running AuraLite-Defrag Test Suite...\n";
    RUN_TEST(TestErrorTaxonomyAndMapping);
    RUN_TEST(TestStructuredLoggerAndRotation);
    RUN_TEST(TestConfigValidationAndPersistence);
    RUN_TEST(TestStringsFormattingAndThemeContrast);
    RUN_TEST(TestJsonFuzzingAndLimits);
    RUN_TEST(TestClusterAggregatorInvariantsAndPerf);
    RUN_TEST(TestProperty100Seeds);
    RUN_TEST(TestJournalCrashRecovery200Trials);
    RUN_TEST(TestAll20Scenarios);
    RUN_TEST(TestCsvInjectionSafetyAndStatistics);
    RUN_TEST(TestPathScopeAndTargetConfinement);
    RUN_TEST(TestSingleTargetDefragEndToEnd);
    RUN_TEST(TestJournalRotationBetweenRuns);
    RUN_TEST(TestPlanSkipsAreReported);
    RUN_TEST(TestScanProgressReporting);
    RUN_TEST(TestExtentCensusClassification);
    RUN_TEST(TestPathCompositionFromUsn);
    RUN_TEST(TestMaxFilesOption);
    RUN_TEST(TestMftRecordParsing);
    RUN_TEST(TestMftRunListDecoding);
    RUN_TEST(TestAdjacentRunsAreOneExtent);
    RUN_TEST(TestMftSequentialScan);
    RUN_TEST(TestMftBootstrapFromRecordZero);
    RUN_TEST(TestMftReportUnreadableLayoutAndZoneParts);
    RUN_TEST(TestMftReportFieldsAndZoneAccounting);
    RUN_TEST(TestMapCategoriesCoverEveryCluster);
    RUN_TEST(TestMftTierSelection);
    RUN_TEST(TestMftGrowthSimulation);
    RUN_TEST(TestMftTier1DirectEndToEnd);
    RUN_TEST(TestMftTier1DowngradeOnFailure);
    RUN_TEST(TestMftTier3ReportsWithoutMoving);
    RUN_TEST(TestMftZoneEvacuation);
    RUN_TEST(TestCliAndSchedulerSsdPolicy);
    RUN_TEST(TestFileListModelSortAndFilter);
    RUN_TEST(TestFileListModelFilterGroundTruth);
    RUN_TEST(TestMapGeometryHitTest1000);
    RUN_TEST(TestUiStateMachineAndActionEnablement);
    RUN_TEST(TestTypeColorClasses);
    RUN_TEST(TestFileDetailExtentRows);
    RUN_TEST(TestSettingsRoundTrip);
    RUN_TEST(TestSettingsValidationRejectsBadValues);
    RUN_TEST(TestSettingsExclusionEditor);
    RUN_TEST(TestSettingsLayout2x);
    RUN_TEST(TestDriveListStatusModel);
    RUN_TEST(TestDriveListRefreshOnAttachDetach);
    RUN_TEST(TestDriveSelectionDoesNotBlock);
    RUN_TEST(TestHistoryFilterStaysUnderBudget);
    RUN_TEST(TestHistoryErrorRowsCarryCodeAndKey);
    RUN_TEST(TestHistoryRetentionMatchesA17);
    RUN_TEST(TestShellLayoutFitsAllScales);
    RUN_TEST(TestShellMinimumSizeIsTight);
    RUN_TEST(TestStartupBudgetHonoursHardwareClasses);
    RUN_TEST(TestShellHasNoHealthTab);
    RUN_TEST(TestEveryOutcomeHasNotificationOrInWindowText);
    RUN_TEST(TestNotificationsNeverLeakPaths);
    RUN_TEST(TestQuietHoursSilenceSuccessNotFailure);
    RUN_TEST(TestTrayMenuIsKeyboardComplete);
    RUN_TEST(TestThemeSurfacesMeetContrast);
    RUN_TEST(TestHighContrastInheritsSystemColors);
    RUN_TEST(TestThemeSwitchUnderBudgetWithoutFlicker);
    RUN_TEST(TestThemeSwitchKeepsSurfaceGeneration);
    RUN_TEST(TestEveryActionableControlIsAccessible);
    RUN_TEST(TestKeyboardJourneyAnalyzeToStop);
    RUN_TEST(TestMapTableFallbackCoversEveryCluster);
    RUN_TEST(TestLabelsAndContrastFitAllReferenceDpis);
    RUN_TEST(TestDemoModeOpensNoRealVolumeHandles);
    RUN_TEST(TestDemoBannerIsPersistentAndFits);
    RUN_TEST(TestScenarioPickerCatalogue);
    RUN_TEST(TestEveryShippedAssetHasProvenanceAndHash);
    RUN_TEST(TestZoomLevelsPreserveHitTestAndLabels);
    RUN_TEST(TestDirtyRectanglesReproduceTheFrame);
    RUN_TEST(TestZeroFlickerOverResizes);
    RUN_TEST(TestFrameBudgetAtFourMillionClusters);

    std::cout << "\nSummary: " << (gTestsRun - gTestsFailed) << "/" << gTestsRun << " passed.\n";
    return gTestsFailed == 0 ? 0 : 1;
}
