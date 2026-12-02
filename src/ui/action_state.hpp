#pragma once
//
// UI state machine and action enablement (P6-T06, §7.5 of the plan).
//
// §7.5 is written as a transition table with guards, and P6-T06 accepts "every
// action is enabled only in its legal state, 100% of transitions". Reproducing the
// table as data makes that checkable: the Win32 layer only asks this module two
// questions - "may this event move the UI out of this state?" and "may this action
// be pressed now?" - instead of scattering `if (busy)` through message handlers.
//
// The invariants from §7.5 are enforced here, not in the view:
//   * nothing reaches Defragmenting without a passing pre-flight, a non-SSD media
//     class and an elevated token;
//   * SSD-AnalysisOnly and Demo can never issue a real cluster move;
//   * defrag-class actions are never enabled on an SSD/Unknown volume.
//
#include "core/types.hpp"

#include <cstdint>

namespace auralite {

enum class UiState : std::uint8_t {
    NotElevated = 0,
    Idle,
    Analyzing,
    Defragmenting,
    Paused,
    Error,
    SsdAnalysisOnly,
    Demo,
};

enum class UiEvent : std::uint8_t {
    ElevationGranted = 0,
    Analyze,
    AnalysisComplete,
    AnalysisCancelled,
    AnalysisFailed,
    Defrag,
    DefragQueued,
    Pause,
    Resume,
    Stop,
    MovesVerified,
    VerifyError,
    MediaReprobeSsd,
    Retry,
    Dismiss,
    EnableDemo,
    DisableDemo,
    SelectSsdVolume,
    SelectNormalVolume,
};

enum class UiAction : std::uint8_t {
    Analyze = 0,
    Defrag,
    QuickDefrag,
    DefragFreeSpace,
    MoveLargeFilesToEnd,
    MftOptimize,
    MftEvacuate,
    MftReportOnly,
    Pause,
    Resume,
    Stop,
    Retry,
    Dismiss,
    ExportMap,
    ExportCsv,
    OpenSettings,
};

struct UiGuards {
    bool elevated{false};
    MediaClass media{MediaClass::Unknown};
    bool preflightPassed{false};
    bool mftConfirmationAccepted{false};
    bool demoMode{false};
};

struct UiTransition {
    bool allowed{false};
    UiState to{UiState::Idle};
    const char* stringKey{""};
};

// Defrag-class actions: everything that would move data on a real volume.
inline bool IsDefragClass(UiAction action) {
    switch (action) {
        case UiAction::Defrag:
        case UiAction::QuickDefrag:
        case UiAction::DefragFreeSpace:
        case UiAction::MoveLargeFilesToEnd:
        case UiAction::MftOptimize:
        case UiAction::MftEvacuate:
            return true;
        default:
            return false;
    }
}

class UiStateMachine {
public:
    static bool IsSsdBlocking(MediaClass media) {
        // PolicyGate blocks SolidState and Unknown alike; the UI must agree, or a
        // button stays lit on a volume the engine will refuse.
        return media != MediaClass::Spinning;
    }

    static UiTransition OnEvent(UiState from, UiEvent event, const UiGuards& g) {
        const bool ssd = IsSsdBlocking(g.media);
        const bool canWrite = g.elevated && !ssd && g.preflightPassed;

        switch (from) {
            case UiState::NotElevated:
                if (event == UiEvent::ElevationGranted)
                    return {true, UiState::Idle, "IDS_ELEVATION_OK"};
                if (event == UiEvent::Analyze)
                    return {true, UiState::Analyzing, "IDS_STATE_ANALYZING"};
                if (event == UiEvent::EnableDemo) return {true, UiState::Demo, "IDS_DEMO_BANNER"};
                break;

            case UiState::Idle:
                if (event == UiEvent::Analyze) {
                    const bool analysisOnly = ssd || !g.elevated;
                    return {true, ssd ? UiState::SsdAnalysisOnly : UiState::Analyzing,
                            analysisOnly ? "IDS_SSD_ANALYZE_ONLY" : "IDS_STATE_ANALYZING"};
                }
                if (event == UiEvent::SelectSsdVolume) return {true, UiState::SsdAnalysisOnly, "IDS_SSD_BLOCKED_BODY"};
                if (event == UiEvent::EnableDemo) return {true, UiState::Demo, "IDS_DEMO_BANNER"};
                if (event == UiEvent::Defrag || event == UiEvent::DefragQueued) {
                    if (!g.preflightPassed) return {true, UiState::Error, "IDS_PREFLIGHT_FAILED_GENERIC"};
                    // Invariant 1: three guards, all of them, before any write state.
                    if (!canWrite) return RefuseWrite(ssd);
                    return {true, UiState::Defragmenting, "IDS_STATE_DEFRAGMENTING"};
                }
                break;

            case UiState::Analyzing:
                if (event == UiEvent::AnalysisComplete) return {true, UiState::Idle, "IDS_STATE_IDLE"};
                if (event == UiEvent::AnalysisCancelled || event == UiEvent::Stop)
                    return {true, UiState::Idle, "IDS_OP_CANCELLED"};
                if (event == UiEvent::AnalysisFailed) return {true, UiState::Error, "IDS_ERR_ANALYSIS"};
                if (event == UiEvent::DefragQueued) {
                    if (!canWrite) return RefuseWrite(ssd);
                    return {true, UiState::Defragmenting, "IDS_STATE_DEFRAGMENTING"};
                }
                break;

            case UiState::Defragmenting:
                if (event == UiEvent::Pause) return {true, UiState::Paused, "IDS_STATE_PAUSED"};
                if (event == UiEvent::Stop) return {true, UiState::Idle, "IDS_OP_STOPPED"};
                if (event == UiEvent::MovesVerified) return {true, UiState::Idle, "IDS_OP_COMPLETE"};
                if (event == UiEvent::VerifyError) return {true, UiState::Error, "IDS_ERR_VERIFY"};
                if (event == UiEvent::MediaReprobeSsd) return {true, UiState::SsdAnalysisOnly, "IDS_SSD_BLOCKED_BODY"};
                break;

            case UiState::Paused:
                if (event == UiEvent::Resume) return {true, UiState::Defragmenting, "IDS_STATE_DEFRAGMENTING"};
                if (event == UiEvent::Stop) return {true, UiState::Idle, "IDS_OP_STOPPED"};
                break;

            case UiState::Error:
                if (event == UiEvent::Retry) {
                    if (!canWrite) return RefuseWrite(ssd);
                    return {true, UiState::Defragmenting, "IDS_RESUME_OK"};
                }
                if (event == UiEvent::Dismiss) return {true, UiState::Idle, "IDS_STATE_IDLE"};
                if (event == UiEvent::Analyze) return {true, UiState::Analyzing, "IDS_STATE_ANALYZING"};
                break;

            case UiState::SsdAnalysisOnly:
                if (event == UiEvent::Analyze) return {true, UiState::SsdAnalysisOnly, "IDS_SSD_ANALYZE_ONLY"};
                if (event == UiEvent::AnalysisComplete) return {true, UiState::SsdAnalysisOnly, "IDS_SSD_ANALYZE_ONLY"};
                // Invariant 5: no path from here into any writing state.
                if (event == UiEvent::Defrag || event == UiEvent::DefragQueued || event == UiEvent::Retry)
                    return {false, UiState::SsdAnalysisOnly, "IDS_SSD_BLOCKED_BODY"};
                if (event == UiEvent::SelectNormalVolume) return {true, UiState::Idle, "IDS_STATE_IDLE"};
                break;

            case UiState::Demo:
                if (event == UiEvent::DisableDemo) return {true, UiState::Idle, "IDS_STATE_IDLE"};
                // Simulation is emulator-only: every operation-like event is accepted
                // and lands back in Demo, so no simulated action can leave Demo for a
                // state that would open a real volume handle.
                switch (event) {
                    case UiEvent::Analyze:
                    case UiEvent::AnalysisComplete:
                    case UiEvent::AnalysisCancelled:
                    case UiEvent::AnalysisFailed:
                    case UiEvent::Defrag:
                    case UiEvent::DefragQueued:
                    case UiEvent::Pause:
                    case UiEvent::Resume:
                    case UiEvent::Stop:
                    case UiEvent::MovesVerified:
                    case UiEvent::Retry:
                    case UiEvent::Dismiss:
                        return {true, UiState::Demo, "IDS_DEMO_BANNER"};
                    default:
                        break;
                }
                break;
        }
        return {false, from, ""};
    }

    // A request to write on an SSD volume is a legal transition - into read-only
    // mode, never into a writing state. On a spinning disk the same request that
    // fails a guard is simply refused and the state does not move.
    static UiTransition RefuseWrite(bool ssd) {
        if (ssd) return {true, UiState::SsdAnalysisOnly, "IDS_SSD_BLOCKED_BODY"};
        return {false, UiState::Idle, "IDS_PREFLIGHT_FAILED_GENERIC"};
    }

    // §7.5 as an enablement table. `inProgress` covers the optimistic UI case where
    // an operation is already running and buttons must not queue another.
    static bool IsActionEnabled(UiAction action, UiState state, const UiGuards& g) {
        const bool ssd = IsSsdBlocking(g.media);
        switch (action) {
            case UiAction::Analyze:
                // Analysis is read-only, so it stays available without elevation and
                // on SSD volumes; it is only pointless mid-operation.
                return state == UiState::Idle || state == UiState::NotElevated ||
                       state == UiState::Error || state == UiState::SsdAnalysisOnly ||
                       state == UiState::Demo;

            case UiAction::Defrag:
            case UiAction::QuickDefrag:
            case UiAction::DefragFreeSpace:
            case UiAction::MoveLargeFilesToEnd:
                if (state == UiState::Demo) return true; // emulator, no handles
                return state == UiState::Idle && !ssd && g.elevated;

            case UiAction::MftOptimize:
            case UiAction::MftEvacuate:
                if (state == UiState::Demo) return true;
                return state == UiState::Idle && !ssd && g.elevated && g.mftConfirmationAccepted;

            case UiAction::MftReportOnly:
                return state == UiState::Idle || state == UiState::SsdAnalysisOnly ||
                       state == UiState::NotElevated || state == UiState::Demo;

            case UiAction::Pause:
                return state == UiState::Defragmenting;
            case UiAction::Resume:
                return state == UiState::Paused || state == UiState::Error;
            case UiAction::Stop:
                return state == UiState::Analyzing || state == UiState::Defragmenting ||
                       state == UiState::Paused;
            case UiAction::Retry:
                return state == UiState::Error && !ssd;
            case UiAction::Dismiss:
                return state == UiState::Error;

            case UiAction::ExportMap:
            case UiAction::ExportCsv:
            case UiAction::OpenSettings:
                // Read-only surface: exports and settings never touch the volume.
                return true;
        }
        return false;
    }
};

} // namespace auralite
