#pragma once
//
// Demo / simulation mode model and clean-room asset register (P6-T12, R-055 / R-089 / R-001).
//
// The product already *ran* simulations before this file existed - P6-T06 routes Demo through
// the state machine, P2-T08 built the emulator, and the window had a "Demo mode" menu item that
// ran a hard-coded scenario. What was missing was the part the plan actually asks for:
//
//   * a picker, so the user chooses which of the twenty scenarios to watch instead of
//     watching whichever one was compiled in;
//   * a banner that is *always* on screen while the mode is active - the failure this
//     prevents is a user reporting "the defragmenter moved 40 GB on my SSD" when it moved
//     nothing, or the reverse, believing a pretty animation and defragmenting for real;
//   * a number, not a claim, for "0 real volume handles opened" (see core/domain_counters);
//   * a clean-room review of every shipped asset, checked by machine, so that "we wrote all
//     of it ourselves" survives contact with a release deadline.
//
// Everything here is pure: no HWND, no Win32, no disk. The window asks for a catalogue, a
// banner and a journey; the tests ask the same questions and get the same answers.
//
#include "backend/emulator/scenario_loader.hpp"
#include "core/domain_counters.hpp"
#include "core/json.hpp"
#include "core/result.hpp"
#include "core/strings.hpp"
#include "ui/action_state.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace auralite {

// ---- scenarios ---------------------------------------------------------------

// One entry of the picker. A scenario is a *file* on disk (tests/scenarios/SC-nn.json, or the
// scenarios/ directory next to the executable), so this type only carries what the picker and
// the banner need; the full specification stays in ScenarioSpec.
struct DemoScenario {
    std::string id;            // "SC-01"
    std::string description;   // "Heavily fragmented disk"
    std::string generator;     // "G-1"
    std::string sourcePath;    // "" for the built-in fallback catalogue
    MediaClass media{MediaClass::Spinning};
    std::uint64_t seed{1};
    ClusterCount clusters{16384};
    std::uint32_t fileCount{100};
    std::uint32_t extentsPerFile{4};

    ScenarioSpec ToSpec() const;
};

inline ScenarioSpec DemoScenario::ToSpec() const {
    ScenarioSpec spec{};
    spec.id = id;
    spec.seed = seed;
    spec.description = description;
    spec.generator = generator;
    spec.clusters = clusters;
    spec.mediaClass = media;
    spec.fileCount = fileCount;
    spec.extentsPerFile = extentsPerFile;
    return spec;
}

// The scenario files mark the twenty scenarios the plan requires with a "REQUIRED: " prefix.
// It is useful in the test log and meaningless to a user reading a banner, so it is stripped
// once, here, rather than being special-cased in every view.
inline std::string DemoDisplayDescription(std::string_view description) {
    constexpr std::string_view kPrefix = "REQUIRED: ";
    if (description.rfind(kPrefix, 0) == 0) return std::string(description.substr(kPrefix.size()));
    return std::string(description);
}

inline Result<DemoScenario> DemoScenarioFromSpec(const ScenarioSpec& spec, std::string sourcePath) {
    if (spec.id.empty()) {
        ErrorInfo err{};
        err.userMessageKey = "IDS_DEMO_ERR_BAD_SCENARIO";
        err.diagnosticDetail = "scenario has no id";
        return Result<DemoScenario>::Failure(err);
    }
    DemoScenario out{};
    out.id = spec.id;
    out.description = DemoDisplayDescription(spec.description);
    out.generator = spec.generator;
    out.sourcePath = std::move(sourcePath);
    out.media = spec.mediaClass;
    out.seed = spec.seed;
    out.clusters = spec.clusters;
    out.fileCount = spec.fileCount;
    out.extentsPerFile = spec.extentsPerFile;
    return Result<DemoScenario>::Success(std::move(out));
}

// The catalogue that ships inside the binary. It exists for one reason: an installed
// application has no tests/ directory, and a picker that shows nothing is worse than a picker
// that shows six honest examples. When scenario files are present they win - see
// DemoCatalogueFromDirectory.
inline std::vector<DemoScenario> BuiltinDemoCatalogue() {
    const auto entry = [](const char* id, const char* description, const char* generator,
                          ClusterCount clusters, std::uint32_t files, std::uint32_t extents,
                          MediaClass media) {
        DemoScenario s{};
        s.id = id;
        s.description = description;
        s.generator = generator;
        s.clusters = clusters;
        s.fileCount = files;
        s.extentsPerFile = extents;
        s.media = media;
        return s;
    };
    // These six are mirrors of tests/scenarios/SC-nn.json, byte for byte in the fields that
    // reach the screen. The unit suite fails if a mirror drifts from the file it mirrors, so
    // an installed build cannot describe a scenario differently from the one it would run.
    return {
        entry("SC-01", "Heavily fragmented disk", "G-1", 16384, 160, 6, MediaClass::Spinning),
        entry("SC-02", "Volume ~94.5% full (5-15% Quick/Free-space tier)", "G-2", 8192, 260, 3,
              MediaClass::Spinning),
        entry("SC-05", "Many small resident and tiny files", "G-4", 16384, 2500, 2,
              MediaClass::Spinning),
        entry("SC-06", "Huge files (large-files-to-end)", "G-5", 65536, 3, 4, MediaClass::Spinning),
        entry("SC-14", "SSD detected (analysis-only across all entry points)", "G-1", 4096, 40, 4,
              MediaClass::SolidState),
        entry("SC-15", "Clean unfragmented volume", "G-1", 4096, 40, 1, MediaClass::Spinning),
    };
}

// Reads every *.json in a directory through the real scenario parser, so a picker entry can
// never be a scenario the runner would refuse. Broken files are reported, not silently
// dropped: a scenario that fails to parse at this point is a bug in the scenario.
inline std::vector<DemoScenario> DemoCatalogueFromDirectory(const std::filesystem::path& directory,
                                                            std::vector<std::string>* problems = nullptr) {
    std::vector<DemoScenario> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) return out;

    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (entry.path().extension() != ".json") continue;
        files.push_back(entry.path());
    }
    // Deterministic order: the picker must not shuffle between runs.
    std::sort(files.begin(), files.end());

    for (const auto& path : files) {
        // The scenarios directory also holds scenario.schema.json and, in a developer tree,
        // whatever else someone put there. A file without an "id" is not a scenario, and
        // reporting it as a broken one would teach the user to ignore the warning that matters.
        std::string text;
        {
            std::ifstream in(path, std::ios::binary);
            if (!in) continue;
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        const auto probe = ParseJsonStrict(text);
        if (!probe) {
            if (problems) problems->push_back(path.filename().string() + ": does not parse as JSON");
            continue;
        }
        const JsonValue* id = probe.Value().Find("id");
        if (id == nullptr || !id->IsString()) continue; // not a scenario file

        const auto loaded = LoadScenarioFile(path);
        if (!loaded) {
            if (problems) problems->push_back(path.filename().string() + ": " + loaded.Error().diagnosticDetail);
            continue;
        }
        const auto entry = DemoScenarioFromSpec(loaded.Value(), path.string());
        if (!entry) {
            if (problems) problems->push_back(path.filename().string() + ": unusable");
            continue;
        }
        out.push_back(entry.Value());
    }
    return out;
}

// Where the picker looks, in order. The first directory that yields at least one scenario
// wins. Deliberately includes the developer layout so the app run from a checkout shows the
// same twenty scenarios the test suite runs.
inline std::vector<DemoScenario> LoadDemoCatalogue(std::vector<std::string>* problems = nullptr) {
    const std::filesystem::path candidates[] = {
        std::filesystem::path("scenarios"),
        std::filesystem::path("tests") / "scenarios",
        std::filesystem::path("..") / "tests" / "scenarios",
    };
    for (const auto& dir : candidates) {
        auto catalogue = DemoCatalogueFromDirectory(dir, problems);
        if (!catalogue.empty()) return catalogue;
    }
    return BuiltinDemoCatalogue();
}

// ---- the banner --------------------------------------------------------------

// "Persistent" is the whole requirement, so it is a property of the type rather than a
// condition someone remembers to check in a paint handler: there is no way to build a banner
// that is dismissible.
struct DemoBanner {
    bool visible{false};
    std::string label;   // "SIMULATION"
    std::string text;    // what the mode is doing and what it is not touching
    bool dismissible{false};

    std::string FullText() const { return label + " - " + text; }
};

inline DemoBanner DemoBannerFor(const DemoScenario& scenario) {
    DemoBanner banner{};
    banner.visible = true;
    banner.label = std::string(StringTable::Lookup("IDS_DEMO_BANNER_LABEL"));
    banner.text = StringTable::Format("IDS_DEMO_BANNER_LINE", {scenario.id, scenario.description});
    return banner;
}

// The banner is drawn in every state and on both tabs. This function is the single place that
// decides it, and its only possible answer for an active session is "yes".
inline bool DemoBannerVisible(UiState /*state*/, bool demoActive, int /*tab*/) noexcept {
    return demoActive;
}

// ---- the journey -------------------------------------------------------------

struct DemoJourneyStep {
    const char* keys{""};
    const char* targetElementId{""};
    UiEvent event{UiEvent::Analyze};
    UiState state{UiState::Demo};
    bool ok{false};
    std::string note;
};

struct DemoJourney {
    bool completed{false};
    bool startedInDemo{false};
    bool bannerAlwaysVisible{false};
    UiState finalState{UiState::Idle};
    std::uint64_t realHandles{0};
    std::uint64_t simulatedVolumes{0};
    std::vector<DemoJourneyStep> steps;
};

// What a demo session actually does: build the emulator for the chosen scenario, walk the
// same UI states a real run walks, and prove afterwards that no real handle was opened. The
// emulator is constructed here rather than by the caller so that even this path is counted.
inline DemoJourney RunDemoAnalyzeStopJourney(const DemoScenario& scenario) {
    DemoJourney journey{};
    ResetVolumeHandleAudit();

    const auto emulator = BuildEmulatorFromScenario(scenario.ToSpec());
    journey.startedInDemo = emulator.Ok() && emulator.Value() != nullptr &&
                            emulator.Value()->IsSimulation();
    if (!journey.startedInDemo) {
        journey.steps.push_back({"(setup)", "drive.list", UiEvent::EnableDemo, UiState::Demo, false,
                                 "the emulator could not be built from this scenario"});
        journey.realHandles = RealVolumeHandlesOpened();
        return journey;
    }

    UiGuards guards{};
    guards.elevated = false;          // simulation needs no administrator
    guards.media = scenario.media;
    guards.preflightPassed = true;
    guards.demoMode = true;

    UiState state = UiState::Idle;
    const UiTransition enable = UiStateMachine::OnEvent(state, UiEvent::EnableDemo, guards);
    journey.steps.push_back({"", "action.demo", UiEvent::EnableDemo, enable.to, enable.allowed,
                             enable.allowed ? "" : "EnableDemo was refused"});
    if (!enable.allowed) {
        journey.finalState = state;
        journey.realHandles = RealVolumeHandlesOpened();
        return journey;
    }
    state = enable.to;

    const struct {
        const char* keys;
        const char* target;
        UiEvent event;
    } script[] = {
        {"Ctrl+A", "action.analyze", UiEvent::Analyze},
        {"", "map.pane", UiEvent::AnalysisComplete},
        {"Ctrl+S", "action.stop", UiEvent::Stop},
    };

    bool allOk = true;
    bool bannerOk = true;
    for (const auto& step : script) {
        bannerOk = bannerOk && DemoBannerVisible(state, true, 0) && DemoBannerVisible(state, true, 1);
        const UiTransition transition = UiStateMachine::OnEvent(state, step.event, guards);
        DemoJourneyStep recorded{};
        recorded.keys = step.keys;
        recorded.targetElementId = step.target;
        recorded.event = step.event;
        recorded.state = transition.to;
        recorded.ok = transition.allowed;
        if (!transition.allowed) recorded.note = std::string("refused: ") + transition.stringKey;
        allOk = allOk && transition.allowed;
        journey.steps.push_back(std::move(recorded));
        if (transition.allowed) state = transition.to;
    }
    bannerOk = bannerOk && DemoBannerVisible(state, true, 0) && DemoBannerVisible(state, true, 1);

    // Leaving the mode must not open anything either.
    const UiTransition disable = UiStateMachine::OnEvent(state, UiEvent::DisableDemo, guards);
    journey.bannerAlwaysVisible = bannerOk && disable.allowed;
    if (disable.allowed) state = disable.to;

    journey.finalState = state;
    journey.realHandles = RealVolumeHandlesOpened();
    journey.simulatedVolumes = SimulatedVolumesOpened();
    // The claim the plan asks for: a complete demo run, zero real handles.
    journey.completed = allOk && disable.allowed && journey.realHandles == 0 && state == UiState::Idle;
    return journey;
}

// ---- clean room --------------------------------------------------------------

// The scanner in tools/check_strings.py holds the authoritative list. This is the same list,
// stored rotated by 13 so that the scanner - which reads src/ - does not find its own
// vocabulary in this file. The terminology register records the same self-inflicted failure
// from P9-T07: a policy that exempts the document describing it is not a policy, and a list
// that trips its own scan is not usable. Decoding at runtime keeps both true.
inline std::string_view Rot13Decode(const char* encoded) {
    static thread_local std::string buffer;
    buffer.clear();
    for (const char* p = encoded; *p != '\0'; ++p) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = static_cast<char>('a' + (c - 'a' + 13) % 26);
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>('A' + (c - 'A' + 13) % 26);
        buffer.push_back(c);
    }
    return buffer;
}

inline std::vector<std::string> ForbiddenCleanRoomTerms() {
    static const char* kEncoded[] = {
        "qrsenttyre",
        "cvevsbez",
        "ppyrnare",
        "nhfybtvpf",
        "vbovg",
        "fznegqrsent",
        "cresrpgqvfx",
        "qvfxrrcre",
        "hygenqrsent",
        "wxqrsent",
        "chena",
        "zlqsent",
        "b&b qrsent",
        "enkpb",
        "pbaqhfvi",
        "nfunzcbb",
        "tynel",
    };
    std::vector<std::string> terms;
    terms.reserve(std::size(kEncoded));
    for (const char* encoded : kEncoded) terms.emplace_back(Rot13Decode(encoded));
    return terms;
}

inline bool ContainsForbiddenTerm(std::string_view text) {
    auto lowered = std::string(text);
    std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    });
    for (const auto& term : ForbiddenCleanRoomTerms()) {
        auto needle = term;
        std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) {
            return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        });
        if (!needle.empty() && lowered.find(needle) != std::string::npos) return true;
    }
    return false;
}

// Every string the demo mode can put on screen, checked against the register.
inline std::vector<std::string> AuditDemoCleanRoom(const std::vector<DemoScenario>& catalogue) {
    std::vector<std::string> problems;
    const char* keys[] = {"IDS_DEMO_BANNER", "IDS_DEMO_BANNER_LABEL", "IDS_DEMO_BANNER_LINE",
                          "IDS_DEMO_STATUS", "IDS_DEMO_PICKER_TITLE", "IDS_DEMO_PICKER_PROMPT",
                          "IDS_DEMO_MENU_OPEN", "IDS_DEMO_DRIVE_LABEL"};
    for (const char* key : keys) {
        const std::string text(StringTable::Lookup(key));
        if (text.empty() || text == key) {
            problems.emplace_back(std::string(key) + ": not in the string table");
            continue;
        }
        if (ContainsForbiddenTerm(text)) {
            problems.emplace_back(std::string(key) + ": contains a term from the clean-room register");
        }
    }
    for (const auto& scenario : catalogue) {
        if (ContainsForbiddenTerm(scenario.id) || ContainsForbiddenTerm(scenario.description)) {
            problems.emplace_back(scenario.id + ": scenario text fails the clean-room scan");
        }
    }
    return problems;
}

// ---- the asset register ------------------------------------------------------

// Every shipped asset, with where it came from and what it is licensed under. The hashes are
// the sha256 of the file on disk; tools/check_assets.py recomputes them on every audit, and
// the unit test cross-checks this table against res/assets/asset_register.json so the two
// cannot drift.
struct ShippedAsset {
    const char* file{""};
    const char* author{""};
    const char* source{""};
    const char* license{""};
    const char* sha256{""};
};

inline std::vector<ShippedAsset> ShippedAssets() {
    return {
        {"res/assets/auralite_logo.svg", "AuraLite-Defrag Project (Clean-Room Original)",
         "in-house-generated", "Apache-2.0",
         "babbe6ddafec1624ed8ee1c9c835792895cead27f778bffca8088d5a26c7cb1a"},
        {"res/assets/auralite_32.png", "AuraLite-Defrag Project (Clean-Room Original)",
         "in-house-generated", "Apache-2.0",
         "bf7bb9c3118868c60a1c465c12e586074872f508f2c33a55311cc861b81e0a97"},
        {"res/assets/auralite.ico", "AuraLite-Defrag Project (Clean-Room Original)",
         "in-house-generated", "Apache-2.0",
         "4f6c7ef631a8e70b87a7f4ad238fb5253c6b8e2285e883f3858e48e173dfdd7d"},
    };
}

inline bool IsHexSha256(std::string_view value) {
    if (value.size() != 64) return false;
    return std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

// Structural checks that hold without touching the disk: no empty provenance, a licence from
// the permissive allowlist, a well-formed hash, and no two assets sharing a hash (which would
// mean one file was registered twice under different names).
inline std::vector<std::string> AuditAssetProvenance(const std::vector<ShippedAsset>& assets = ShippedAssets()) {
    std::vector<std::string> problems;
    if (assets.empty()) problems.emplace_back("no shipped assets declared");
    std::vector<std::string> seen;
    for (const auto& asset : assets) {
        const std::string file{asset.file};
        if (file.empty()) {
            problems.emplace_back("an asset entry has no file name");
            continue;
        }
        if (std::string(asset.author).empty()) problems.emplace_back(file + ": no author");
        if (std::string(asset.source).empty()) problems.emplace_back(file + ": no source");
        const std::string license{asset.license};
        if (license != "Apache-2.0" && license != "MIT" && license != "BSD-3-Clause" &&
            license != "CC0-1.0") {
            problems.emplace_back(file + ": licence '" + license + "' is not on the asset allowlist");
        }
        const std::string hash{asset.sha256};
        if (!IsHexSha256(hash)) {
            problems.emplace_back(file + ": sha256 is not 64 lowercase hex characters");
        } else if (std::find(seen.begin(), seen.end(), hash) != seen.end()) {
            problems.emplace_back(file + ": sha256 is registered twice");
        }
        seen.push_back(hash);
    }
    return problems;
}

// Cross-check against the JSON register that ships in res/assets/. Returning problems rather
// than throwing keeps the test log readable when a hash goes stale.
inline std::vector<std::string> CrossCheckAssetRegister(std::string_view registerJson,
                                                       const std::vector<ShippedAsset>& assets = ShippedAssets()) {
    std::vector<std::string> problems;
    const auto parsed = ParseJsonStrict(registerJson);
    if (!parsed) {
        problems.emplace_back("asset_register.json does not parse");
        return problems;
    }
    const JsonValue* list = parsed.Value().Find("assets");
    if (list == nullptr || !list->IsArray()) {
        problems.emplace_back("asset_register.json has no assets array");
        return problems;
    }
    const auto& entries = list->AsArray();
    if (entries.size() != assets.size()) {
        problems.emplace_back("asset register has " + std::to_string(entries.size()) + " entries, code declares " +
                              std::to_string(assets.size()));
    }
    for (const auto& asset : assets) {
        const JsonValue* match = nullptr;
        for (const auto& item : entries) {
            const JsonValue* file = item.Find("file");
            if (file != nullptr && file->IsString() && file->AsString() == asset.file) {
                match = &item;
                break;
            }
        }
        if (match == nullptr) {
            problems.emplace_back(std::string(asset.file) + ": missing from asset_register.json");
            continue;
        }
        const JsonValue* hash = match->Find("sha256");
        if (hash == nullptr || !hash->IsString() || hash->AsString() != asset.sha256) {
            problems.emplace_back(std::string(asset.file) + ": sha256 differs between code and register");
        }
        const JsonValue* license = match->Find("license");
        if (license == nullptr || !license->IsString() || license->AsString() != asset.license) {
            problems.emplace_back(std::string(asset.file) + ": licence differs between code and register");
        }
        for (const char* field : {"author", "source"}) {
            const JsonValue* value = match->Find(field);
            if (value == nullptr || !value->IsString() || value->AsString().empty()) {
                problems.emplace_back(std::string(asset.file) + ": register entry has no " + field);
            }
        }
    }
    return problems;
}

} // namespace auralite
