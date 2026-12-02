#pragma once

#include "core/config.hpp"
#include "core/logger.hpp"
#include "engine/operation_controller.hpp"
#include "engine/policy_gate.hpp"
#include "reporting/cluster_aggregator.hpp"
#include "ui/accessibility_model.hpp"
#include "ui/demo_model.hpp"
#include "ui/action_state.hpp"
#include "reporting/operation_history.hpp"
#include "ui/drive_list_model.hpp"
#include "ui/d2d_renderer.hpp"
#include "ui/file_list_model.hpp"
#include "ui/notification_model.hpp"
#include "ui/shell_layout.hpp"
#include "ui/startup_budget.hpp"
#include "ui/theme_tokens.hpp"
#include "ui/theme.hpp"

#ifdef _WIN32
#include <windows.h>
#include <commctrl.h>
// The project compiles with WIN32_LEAN_AND_MEAN (cmake/CompilerOptions.cmake), so windows.h
// does not pull in shellapi.h and NOTIFYICONDATAW is undefined without this line. mingw pulls
// it in transitively, which is exactly why `make wincheck` did not catch it - MSVC did.
#include <shellapi.h>
#endif

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <mutex>
#include <thread>
#include <vector>

namespace auralite {

class MainWindow {
public:
    MainWindow();
    ~MainWindow();

#ifdef _WIN32
    bool Create(HINSTANCE hInst, int nCmdShow);
    int RunMessageLoop();
#endif

private:
#ifdef _WIN32
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void CreateControls();
    void CreateMenus();
    void CreateAccelerators();
    void ToggleMapTable();
    void SetZoom(int zoom);
    void PopulateMapTable();
    LRESULT HandleAccelerator(UINT commandId);
    void Relayout(UINT dpi);
    ShellContent ShellStrings() const;
    int DpiPercent() const;
    int DpiPercentFor(HINSTANCE hInst) const;
    void EnforceMinimumSize();
    std::int64_t StartupElapsedMs() const;
    void LogStartupSummary();
    void RefreshVolumeList(bool force = false);
    void StartOperation(DefragMode mode, bool dryRun);
    void UpdateActionStates();
    void PopulateFileList();
    void SortFileList(int columnIndex);
    void OnFileListGetDispInfo(NMLVDISPINFOW* info);
    void ToggleFragmentFilter();
    void ShowFileDetail(int rowIndex);
    void ShowSettingsDialog();
    void ShowHistoryDialog();
    void CreateTrayIcon();
    void UpdateTrayIcon();
    void DestroyTrayIcon();
    void ShowTrayMenu();
    void HandleTrayMessage(LPARAM lParam);
    void ShowTrayBalloon(const NotificationMessage& message);
    void NotifyOutcome(const OutcomeInputs& inputs, const NotificationContext& context);
    UiGuards CurrentGuards() const;
    UiState CurrentUiState() const;
    std::string CurrentStateSentence() const;
    void RecordHistoryEntry(const VolumeId& volume, DefragMode mode, bool dryRun, bool demo,
                            std::chrono::system_clock::time_point startedAt,
                            const AnalysisSnapshot& before, const AnalysisSnapshot& after,
                            const Result<ExecutionOutcome>& runResult);
    void SwitchTheme(ThemeMode mode);
    void ApplyRuntimeTheme(ThemeMode mode);
    void RefreshFromSystemTheme();
    void ToggleDemoMode();
    void ShowScenarioPicker();
    void StartDemoScenario(const DemoScenario& scenario);
    void ExportPng();
    void ExportCsv();
    void ShowAboutDialog();
    std::wstring LoadResString(UINT id) const;

    HINSTANCE hInst_{nullptr};
    HWND hwnd_{nullptr};
    HWND hwndToolbar_{nullptr};
    HWND hwndDriveList_{nullptr};
    HWND hwndTabs_{nullptr};
    HWND hwndFileList_{nullptr};
    HWND hwndStatus_{nullptr};
    HMENU hMenu_{nullptr};

    UINT currentDpi_{96};
    int activeTab_{0}; // 0 = Drive map, 1 = File list
    int zoomFactor_{1};
    bool demoMode_{false};
    DemoScenario demoScenario_{};
    std::vector<DemoScenario> demoCatalogue_;
    bool isElevated_{false};

    AppConfig config_{};
    StructuredLogger logger_{};
    StartupBudget startup_{};
    NotificationCenter notifications_{};
    NOTIFYICONDATAW trayData_{};
    bool trayAdded_{false};
    bool trayHintShown_{false};
    HICON trayIcon_{nullptr};
    HWND hwndMapTable_{nullptr};
    bool mapTableVisible_{false};
    HACCEL hAccel_{nullptr};
    std::chrono::steady_clock::time_point startupOrigin_{};
    bool startupFirstPaintLogged_{false};
    ShellLayout lastLayout_{};
    PolicyGate policy_{};
    OperationController controller_;
    ThemePalette palette_{};
    ThemeRuntime themeRuntime_{};
    D2DRenderer renderer_;

    // P6-T04: the file list is a virtual list over this model. The model owns one
    // copy of the entries plus a row index; the control owns nothing.
    FileListModel fileModel_{};
    FileFilter fileFilter_{};
    FileSortColumn sortColumn_{FileSortColumn::Name};
    bool sortAscending_{true};
    std::wstring cellText_{}; // backing buffer for LVN_GETDISPINFO

    // P6-T02: one source of truth for the volume list. The model keeps the selection
    // by volume id, so a refresh that adds or removes a volume does not move it.
    DriveListModel driveModel_{};

    // P6-T08: operation history, persisted next to the settings and trimmed by A-17.
    OperationHistory history_{};
    int volumePollTicks_{0};     // 2 s backstop for volume arrival/removal
    int selectedDriveIndex_{-1}; // mirror of driveModel_.SelectedIndex() for the control

    // Fragmentation of the volume the last analysis looked at, so the drive list can
    // show a real percentage instead of "not analysed" once a scan has run.
    VolumeId analysedVolume_{};
    double analysedFragPct_{-1.0};

    mutable std::mutex stateMutex_;
    AnalysisSnapshot latestAnalysis_{};
    ClusterGrid latestGrid_{};
    ProgressSnapshot latestProgress_{};

    CancelToken cancelToken_{};
    std::thread worker_;
#endif
};

} // namespace auralite
