#include "ui/main_window.hpp"
#include "backend/emulator/emulator_backend.hpp"
#include "backend/emulator/scenario_loader.hpp"
#include "backend/ntfs/media_detector.hpp"
#include "backend/ntfs/ntfs_backend.hpp"
#include "core/strings.hpp"
#include "engine/journal.hpp"
#include "platform/win32_platform.hpp"
#include "reporting/csv_exporter.hpp"
#include "reporting/statistics.hpp"
#include "ui/file_detail_model.hpp"
#include "ui/settings_model.hpp"
#include "ui/type_colors.hpp"
#include "ui/wic_exporter.hpp"

#include <algorithm>
#include <cstdlib>

#ifdef _WIN32
#include "../../res/strings/ids.h"
#include <commdlg.h>
#include <windowsx.h>
#include <dbt.h>
#include <shellapi.h>
#endif

namespace auralite {

#ifdef _WIN32

namespace {

// Copy a std::wstring into a fixed-size wide buffer, always terminating.
//
// std::wcsncpy is on MSVC's C4996 list (the Windows build treats that as an error) and it
// also does not terminate the buffer when the source is longer than the destination - the
// tooltip and the balloon text are user-facing sizes, so that is a real truncation hazard,
// not a style issue. This does the one thing both the compiler and the user need.
template <std::size_t N>
void CopyWideBuffer(wchar_t (&destination)[N], const std::wstring& source) noexcept {
    static_assert(N > 0, "a buffer with no room cannot hold a string");
    const std::size_t count = source.size() < N - 1 ? source.size() : N - 1;
    std::copy_n(source.data(), count, destination);
    destination[count] = L'\0';
}

constexpr UINT WM_AURALITE_SNAPSHOT = WM_APP + 101;
constexpr UINT WM_AURALITE_OP_DONE = WM_APP + 102;
constexpr UINT_PTR kUiTimerId = 1;
constexpr UINT WM_AURALITE_SETTINGS_APPLIED = WM_APP + 103;
constexpr UINT WM_AURALITE_TRAY = WM_APP + 104;
constexpr UINT kTrayIconId = 1;

class UiProgressSink final : public IProgressSink {
public:
    UiProgressSink(HWND hwnd, std::mutex& mtx, ProgressSnapshot& dst)
        : hwnd_(hwnd), mtx_(mtx), dst_(dst) {}

    void OnSnapshot(const ProgressSnapshot& snapshot) override {
        {
            std::lock_guard lock(mtx_);
            dst_ = snapshot;
        }
        ::PostMessageW(hwnd_, WM_AURALITE_SNAPSHOT, 0, 0);
    }

    void OnEvent(const LogEvent&) override {}

private:
    HWND hwnd_;
    std::mutex& mtx_;
    ProgressSnapshot& dst_;
};

// Defined with the settings dialog further down; declared here so start-up can read
// the saved configuration before any control exists.
std::filesystem::path SettingsConfigPath();
std::filesystem::path HistoryFilePath();

const char* ModeName(DefragMode mode) {
    switch (mode) {
        case DefragMode::Analyze: return "Analyze";
        case DefragMode::FullDefrag: return "Full";
        case DefragMode::QuickDefrag: return "Quick";
        case DefragMode::DefragFreeSpace: return "FreeSpace";
        case DefragMode::MoveLargeToEnd: return "MoveLarge";
        case DefragMode::SingleFileOrFolder: return "SingleItem";
        case DefragMode::MftOptimize: return "MftOptimize";
        case DefragMode::MftZoneEvacuate: return "MftEvacuate";
    }
    return "Unknown";
}

const wchar_t* FileStateLabel(FileState state) {
    switch (state) {
        case FileState::Ready: return L"Ready";
        case FileState::Fragmented: return L"Fragmented";
        case FileState::Unmovable: return L"Unmovable";
        case FileState::Excluded: return L"Excluded";
        case FileState::InProgress: return L"In progress";
        case FileState::Skipped: return L"Skipped";
        case FileState::Defragmented: return L"Defragmented";
    }
    return L"Unknown";
}

// Menu command ids for the accelerator table, resolved from the names the key map uses so the
// table and the audit cannot drift apart.
UINT AcceleratorCommandFor(const KeyBinding& binding) {
    const std::string name{binding.menuCommand};
    if (name == "IDM_ACTION_ANALYZE") return IDM_ACTION_ANALYZE;
    if (name == "IDM_ACTION_DEFRAG") return IDM_ACTION_DEFRAG;
    if (name == "IDM_ACTION_PAUSE") return IDM_ACTION_PAUSE;
    if (name == "IDM_ACTION_STOP") return IDM_ACTION_STOP;
    if (name == "IDM_TOOLS_HISTORY") return IDM_TOOLS_HISTORY;
    if (name == "IDM_TOOLS_SETTINGS") return IDM_TOOLS_SETTINGS;
    if (name == "IDM_VIEW_MAP_TABLE") return IDM_VIEW_MAP_TABLE;
    if (name == "IDM_TOOLS_DEMO_SCENARIO") return IDM_TOOLS_DEMO_SCENARIO;
    return 0; // view-only keys are handled in WM_KEYDOWN, not by the accelerator table
}

} // namespace

MainWindow::MainWindow()
    : policy_(config_),
      controller_(policy_, logger_),
      palette_(GetThemePalette(ThemeMode::Light)) {
    // The runtime starts from the light palette and is applied properly once the window
    // exists and the system colours can be read.
    themeRuntime_.RegisterSurfaces(ThemedSurfaces().size());
}

MainWindow::~MainWindow() {
    cancelToken_.RequestCancel();
    if (worker_.joinable()) {
        worker_.join();
    }
}

std::wstring MainWindow::LoadResString(UINT id) const {
    wchar_t buf[1024]{};
    int len = ::LoadStringW(hInst_, id, buf, 1024);
    if (len > 0) return std::wstring(buf, static_cast<std::size_t>(len));
    return L"AuraLite-Defrag";
}

bool MainWindow::Create(HINSTANCE hInst, int nCmdShow) {
    // Settings persist between runs (P6-T07 accept 1): read the file before any
    // control is created, so the first paint already uses the saved theme and grid.
    {
        auto loaded = LoadConfigFile(SettingsConfigPath());
        if (loaded) {
            config_ = loaded.Value();
            palette_ = GetThemePalette(config_.theme);
        }
        // P6-T08: the history is read before any control exists and trimmed by A-17 on
        // load, so a machine that has been running for a year does not open slowly.
        (void)history_.LoadFromFile(HistoryFilePath());
        const std::int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count();
        history_.ApplyRetention(static_cast<int>(config_.logRetentionDays),
                                config_.maxHistoryOperations, now);
    }
    hInst_ = hInst;
    isElevated_ = Win32Platform::IsCurrentProcessElevated();
    // P6-T01: the budget is measured to the first paint, so the origin is taken before any
    // control exists. The drive enumeration that follows is on a worker and cannot delay it.
    startupOrigin_ = std::chrono::steady_clock::now();
    startup_.Mark(StartupBudget::kStageAppStart, 0);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_BAR_CLASSES};
    ::InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = MainWindow::WndProc;
    wc.hInstance = hInst_;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"AuraLiteDefragMainWindow";
    if (!::RegisterClassExW(&wc)) return false;

    const std::wstring title = LoadResString(IDS_APP_TITLE);
    // P6-T01: 1100x720 is a 100% size. Under PMv2 the numbers passed to CreateWindowExW are
    // physical pixels, so the default is scaled here - otherwise the first frame on a 150%
    // laptop opens at two thirds of the intended size. The model's floor is applied after
    // the window exists, when the real DPI and the real status-bar height are known.
    const int initialWidth = ScaleDip(1100, DpiPercentFor(hInst));
    const int initialHeight = ScaleDip(720, DpiPercentFor(hInst));
    hwnd_ = ::CreateWindowExW(
        0, wc.lpszClassName, title.c_str(),
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, initialWidth, initialHeight,
        nullptr, nullptr, hInst_, this);
    if (!hwnd_) return false;

    currentDpi_ = ::GetDpiForWindow(hwnd_);
    startup_.Mark(StartupBudget::kStageWindowCreated, StartupElapsedMs());
    CreateMenus();
    CreateControls();
    CreateAccelerators();
    renderer_.Initialize(hwnd_);
    RefreshVolumeList();
    Relayout(currentDpi_);
    UpdateActionStates();
    EnforceMinimumSize();
    startup_.Mark(StartupBudget::kStageControlsCreated, StartupElapsedMs());
    ::SetTimer(hwnd_, kUiTimerId, 100, nullptr); // 10 Hz coalesced UI refresh
    // P6-T10: the tray icon is created once and kept for the session, so a balloon can be
    // shown after the user has closed the window to the notification area.
    notifications_.SetPolicy(NotificationPolicy::FromConfig(config_));
    ApplyRuntimeTheme(config_.theme);
    CreateTrayIcon();

    ::ShowWindow(hwnd_, nCmdShow);
    ::UpdateWindow(hwnd_);
    return true;
}

int MainWindow::RunMessageLoop() {
    // P6-T11: three steps, in this order, are what make the window drivable without a mouse.
    //   1. TranslateAcceleratorW gives every action a key (Ctrl+A ... Ctrl+T);
    //   2. IsDialogMessageW gives Tab/Shift+Tab navigation between the panes and the dialogs'
    //      own controls, which is the behaviour a keyboard user expects from a window;
    //   3. DispatchMessageW does the rest.
    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (hAccel_ != nullptr && ::TranslateAcceleratorW(hwnd_, hAccel_, &msg) != 0) continue;
        if (::IsDialogMessageW(hwnd_, &msg)) continue;
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}


void MainWindow::PopulateMapTable() {
    if (hwndMapTable_ == nullptr) return;
    std::lock_guard lock(stateMutex_);
    const MapAccessibleTable table = BuildMapAccessibleTable(latestGrid_);
    ListView_DeleteAllItems(hwndMapTable_);
    int row = 0;
    for (std::size_t i = 0; i < table.rows.size(); ++i) {
        const MapTableRow& item = table.rows[i];
        const std::wstring range = Win32Platform::Utf8ToWide(
            StringTable::Format("IDS_A11Y_MAP_REGION", {std::to_string(item.first),
                                                        std::to_string(item.first + item.count - 1)}));
        const std::wstring category =
            Win32Platform::Utf8ToWide(std::string(StringTable::Lookup(ClusterCategoryNameKey(item.category))));
        const std::wstring file = Win32Platform::Utf8ToWide(item.fileName);
        LVITEMW lv{};
        lv.mask = LVIF_TEXT;
        lv.iItem = row;
        lv.pszText = const_cast<LPWSTR>(range.c_str());
        ListView_InsertItem(hwndMapTable_, &lv);
        ListView_SetItemText(hwndMapTable_, row, 1, const_cast<LPWSTR>(category.c_str()));
        ListView_SetItemText(hwndMapTable_, row, 2, const_cast<LPWSTR>(file.c_str()));
        ++row;
    }
    if (!table.Complete()) {
        // The truncated table says so in its last row instead of pretending to be the volume.
        const std::wstring omitted = Win32Platform::Utf8ToWide(table.OmittedText());
        LVITEMW lv{};
        lv.mask = LVIF_TEXT;
        lv.iItem = row;
        lv.pszText = const_cast<LPWSTR>(omitted.c_str());
        ListView_InsertItem(hwndMapTable_, &lv);
    }
}

void MainWindow::SetZoom(int zoom) {
    // P7-T02: the level is clamped to what the volume can show. Offering 16x on a volume whose
    // cells already cover one cluster magnifies a single cluster into sixteen - a picture of
    // nothing, with a label that claims otherwise.
    int effective = zoom;
    ClusterCount total = 0;
    {
        std::lock_guard lock(stateMutex_);
        total = latestGrid_.totalClusters;
        if (!latestGrid_.cells.empty() && total > 0) {
            const int useful = MaxUsefulZoom(total, static_cast<int>(latestGrid_.cols),
                                             static_cast<int>(latestGrid_.rows));
            if (effective > useful) effective = useful;
        }
    }
    zoomFactor_ = std::max(1, effective);
    ::CheckMenuItem(hMenu_, IDM_VIEW_ZOOM_1X, MF_BYCOMMAND | (zoomFactor_ == 1 ? MF_CHECKED : MF_UNCHECKED));
    ::CheckMenuItem(hMenu_, IDM_VIEW_ZOOM_4X, MF_BYCOMMAND | (zoomFactor_ == 4 ? MF_CHECKED : MF_UNCHECKED));
    ::CheckMenuItem(hMenu_, IDM_VIEW_ZOOM_16X, MF_BYCOMMAND | (zoomFactor_ == 16 ? MF_CHECKED : MF_UNCHECKED));
    // The whole map pane, not just the changed cells: a zoom changes every cell.
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ToggleMapTable() {
    if (hwndMapTable_ == nullptr) return;
    mapTableVisible_ = !mapTableVisible_;
    ::CheckMenuItem(hMenu_, IDM_VIEW_MAP_TABLE,
                    MF_BYCOMMAND | (mapTableVisible_ ? MF_CHECKED : MF_UNCHECKED));
    if (mapTableVisible_) {
        PopulateMapTable();
        activeTab_ = 0;
        TabCtrl_SetCurSel(hwndTabs_, 0);
        Relayout(currentDpi_);
        ::SetFocus(hwndMapTable_); // a keyboard user asked for the table: put the caret in it
    } else {
        Relayout(currentDpi_);
        ::SetFocus(hwndTabs_);
    }
}

LRESULT MainWindow::HandleAccelerator(UINT commandId) {
    ::SendMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(commandId, 1), 0);
    return 0;
}

void MainWindow::CreateAccelerators() {
    // Built from the same table the accessibility model audits, so the shortcut a screen
    // reader announces and the shortcut that actually fires cannot drift apart.
    std::vector<ACCEL> entries;
    entries.reserve(KeyBindings().size());
    for (const auto& binding : KeyBindings()) {
        if (binding.vk == 0 || std::string(binding.keys).rfind("Win+", 0) == 0) continue; // the shell owns Win+B
        const UINT command = AcceleratorCommandFor(binding);
        if (command == 0) continue; // F6 cycles focus and is handled in WM_KEYDOWN
        ACCEL accel{};
        accel.fVirt = FVIRTKEY;
        if (binding.ctrl) accel.fVirt |= FCONTROL;
        if (binding.shift) accel.fVirt |= FSHIFT;
        if (binding.alt) accel.fVirt |= FALT;
        accel.key = static_cast<WORD>(binding.vk);
        accel.cmd = static_cast<WORD>(command);
        entries.push_back(accel);
    }
    if (!entries.empty()) {
        hAccel_ = ::CreateAcceleratorTableW(entries.data(), static_cast<int>(entries.size()));
    }
}

LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<MainWindow*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<MainWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HandleMessage(msg, wParam, lParam);
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

void MainWindow::CreateMenus() {
    hMenu_ = ::CreateMenu();

    HMENU hFile = ::CreatePopupMenu();
    ::AppendMenuW(hFile, MF_STRING, IDM_FILE_EXPORT_PNG, L"Export Map &PNG...");
    ::AppendMenuW(hFile, MF_STRING, IDM_FILE_EXPORT_CSV, L"Export &CSV...");
    ::AppendMenuW(hFile, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(hFile, MF_STRING, IDM_FILE_EXIT, L"E&xit");

    HMENU hAction = ::CreatePopupMenu();
    ::AppendMenuW(hAction, MF_STRING, IDM_ACTION_ANALYZE, L"&Analyze");
    ::AppendMenuW(hAction, MF_STRING, IDM_ACTION_DEFRAG, L"&Defrag");
    ::AppendMenuW(hAction, MF_STRING, IDM_ACTION_QUICK, L"&Quick Defrag");
    ::AppendMenuW(hAction, MF_STRING, IDM_ACTION_FREE_SPACE, L"Defrag &Free Space");
    ::AppendMenuW(hAction, MF_STRING, IDM_ACTION_MOVE_LARGE, L"Move &Large Files to End");
    ::AppendMenuW(hAction, MF_STRING, IDM_ACTION_DRY_RUN, L"Dry-&Run Simulation");
    ::AppendMenuW(hAction, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(hAction, MF_STRING, IDM_ACTION_PAUSE, L"&Pause");
    ::AppendMenuW(hAction, MF_STRING, IDM_ACTION_RESUME, L"&Resume");
    ::AppendMenuW(hAction, MF_STRING, IDM_ACTION_STOP, L"&Stop");

    HMENU hView = ::CreatePopupMenu();
    ::AppendMenuW(hView, MF_STRING, IDM_VIEW_DRIVE_MAP, L"Drive &Map");
    ::AppendMenuW(hView, MF_STRING, IDM_VIEW_FILE_LIST, L"&File List");
    ::AppendMenuW(hView, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(hView, MF_STRING, IDM_VIEW_REFRESH, L"&Refresh Drives");
    ::AppendMenuW(hView, MF_STRING, IDM_VIEW_TOGGLE_THEME, L"Toggle &Light/Dark Theme");
    ::AppendMenuW(hView, MF_STRING, IDM_VIEW_ZOOM_1X, L"Zoom &1x");
    ::AppendMenuW(hView, MF_STRING, IDM_VIEW_ZOOM_4X, L"Zoom &4x");
    ::AppendMenuW(hView, MF_STRING, IDM_VIEW_ZOOM_16X, L"Zoom 1&6x");
    ::AppendMenuW(hView, MF_SEPARATOR, 0, nullptr);
    // Keyboard route to the same sorts the column headers offer (P6-T04 accept 3).
    HMENU hSort = ::CreatePopupMenu();
    ::AppendMenuW(hSort, MF_STRING, IDM_VIEW_SORT_NAME, L"&Name");
    ::AppendMenuW(hSort, MF_STRING, IDM_VIEW_SORT_SIZE, L"&Size");
    ::AppendMenuW(hSort, MF_STRING, IDM_VIEW_SORT_FRAGMENTS, L"&Fragments");
    ::AppendMenuW(hSort, MF_STRING, IDM_VIEW_SORT_STATE, L"&State");
    ::AppendMenuW(hSort, MF_STRING, IDM_VIEW_SORT_PATH, L"&Path");
    ::AppendMenuW(hSort, MF_STRING, IDM_VIEW_SORT_TYPE, L"F&ile type");
    ::AppendMenuW(hView, MF_POPUP, reinterpret_cast<UINT_PTR>(hSort), L"&Sort by");
    ::AppendMenuW(hView, MF_STRING, IDM_VIEW_FILTER_FRAGMENTED, L"&Fragmented files only\tCtrl+F");
    ::AppendMenuW(hView, MF_STRING, IDM_VIEW_FILE_DETAIL, L"File &details...\tEnter");
    // P6-T11: the map is a picture; this is the same information as a standard list view,
    // which UI Automation exposes as a table. Ctrl+T.
    ::AppendMenuW(hView, MF_STRING, IDM_VIEW_MAP_TABLE, L"Map as &table\tCtrl+T");

    HMENU hTools = ::CreatePopupMenu();
    ::AppendMenuW(hTools, MF_STRING, IDM_TOOLS_HISTORY, L"Operation &History...");
    ::AppendMenuW(hTools, MF_STRING, IDM_TOOLS_SETTINGS, L"&Settings...");
    ::AppendMenuW(hTools, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(hTools, MF_STRING, IDM_TOOLS_DEMO_MODE, L"Demo / &Simulation Mode");
    // P6-T12: the picker. The mode toggle above turns simulation on and off; this chooses
    // which of the shipped scenarios it runs.
    ::AppendMenuW(hTools, MF_STRING, IDM_TOOLS_DEMO_SCENARIO, L"Simulation &scenario...\tCtrl+Shift+D");

    HMENU hHelp = ::CreatePopupMenu();
    ::AppendMenuW(hHelp, MF_STRING, IDM_HELP_ABOUT, L"&About AuraLite-Defrag");

    ::AppendMenuW(hMenu_, MF_POPUP, reinterpret_cast<UINT_PTR>(hFile), L"&File");
    ::AppendMenuW(hMenu_, MF_POPUP, reinterpret_cast<UINT_PTR>(hAction), L"&Action");
    ::AppendMenuW(hMenu_, MF_POPUP, reinterpret_cast<UINT_PTR>(hView), L"&View");
    ::AppendMenuW(hMenu_, MF_POPUP, reinterpret_cast<UINT_PTR>(hTools), L"&Tools");
    ::AppendMenuW(hMenu_, MF_POPUP, reinterpret_cast<UINT_PTR>(hHelp), L"&Help");
    ::SetMenu(hwnd_, hMenu_);
}

void MainWindow::CreateControls() {
    hwndDriveList_ = ::CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"Drive list",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        0, 0, 240, 400, hwnd_, reinterpret_cast<HMENU>(IDC_DRIVE_LIST), hInst_, nullptr);
    ListView_SetExtendedListViewStyle(hwndDriveList_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);

    auto addCol = [](HWND lv, int idx, const wchar_t* text, int w) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.pszText = const_cast<LPWSTR>(text);
        col.cx = w;
        ListView_InsertColumn(lv, idx, &col);
    };
    // P6-T01: column widths are DIPs. A list view measures in pixels, so the same numbers
    // at 200% would halve every column and clip "Fragmented" - the acceptance wording.
    const int percent = DpiPercent();
    addCol(hwndDriveList_, 0, L"Volume", ScaleDip(150, percent));
    addCol(hwndDriveList_, 1, L"FS", ScaleDip(55, percent));
    addCol(hwndDriveList_, 2, L"Media", ScaleDip(70, percent));
    addCol(hwndDriveList_, 3, L"Capacity", ScaleDip(90, percent));
    addCol(hwndDriveList_, 4, L"Free", ScaleDip(70, percent));
    addCol(hwndDriveList_, 5, L"Fragmented", ScaleDip(90, percent));
    addCol(hwndDriveList_, 6, L"Status", ScaleDip(260, percent));

    hwndTabs_ = ::CreateWindowExW(
        0, WC_TABCONTROLW, L"Main views",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        250, 0, 600, 32, hwnd_, reinterpret_cast<HMENU>(IDC_MAIN_TABS), hInst_, nullptr);
    // The tab labels come from the string table, not from literals: they are the strings
    // the 2x-expansion check measures, and the only place that decides how many tabs exist.
    const std::wstring tabMap = LoadResString(IDS_TAB_DRIVE_MAP);
    const std::wstring tabFiles = LoadResString(IDS_TAB_FILE_LIST);
    TCITEMW t0{TCIF_TEXT, 0, 0, const_cast<LPWSTR>(tabMap.c_str()), 0, 0, 0};
    TCITEMW t1{TCIF_TEXT, 0, 0, const_cast<LPWSTR>(tabFiles.c_str()), 0, 0, 0};
    TabCtrl_InsertItem(hwndTabs_, 0, &t0);
    TabCtrl_InsertItem(hwndTabs_, 1, &t1);

    hwndFileList_ = ::CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"File list",
        WS_CHILD | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_OWNERDATA,
        250, 40, 600, 400, hwnd_, reinterpret_cast<HMENU>(IDC_FILE_LIST), hInst_, nullptr);
    ListView_SetExtendedListViewStyle(hwndFileList_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    addCol(hwndFileList_, 0, L"Name", ScaleDip(180, percent));
    addCol(hwndFileList_, 1, L"Fragments", ScaleDip(80, percent));
    addCol(hwndFileList_, 2, L"Size", ScaleDip(100, percent));
    addCol(hwndFileList_, 3, L"State", ScaleDip(100, percent));
    addCol(hwndFileList_, 4, L"Path", ScaleDip(300, percent));

    // P6-T11: the accessible table over the map. A standard report list view, so Windows
    // exposes it to UI Automation as a table without a single line of provider code.
    hwndMapTable_ = ::CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, Win32Platform::Utf8ToWide(std::string(StringTable::Lookup("IDS_A11Y_MAP_TABLE"))).c_str(),
        WS_CHILD | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
        250, 40, 600, 400, hwnd_, reinterpret_cast<HMENU>(IDC_MAP_TABLE), hInst_, nullptr);
    ListView_SetExtendedListViewStyle(hwndMapTable_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    addCol(hwndMapTable_, 0, L"Clusters", ScaleDip(200, percent));
    addCol(hwndMapTable_, 1, L"Category", ScaleDip(260, percent));
    addCol(hwndMapTable_, 2, L"File", ScaleDip(300, percent));

    hwndStatus_ = ::CreateWindowExW(
        0, STATUSCLASSNAMEW, L"",
        WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
        0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_STATUS_BAR), hInst_, nullptr);
    ::SendMessageW(hwndStatus_, SB_SETTEXTW, 0,
                   reinterpret_cast<LPARAM>(LoadResString(isElevated_ ? IDS_ELEVATION_OK : IDS_ELEVATION_REQUIRED).c_str()));
}


UiGuards MainWindow::CurrentGuards() const {
    const DriveRow* selected = driveModel_.SelectedRow();
    const bool hasDrive = selected != nullptr && selected->selectable;
    UiGuards guards{};
    guards.elevated = isElevated_;
    guards.media = hasDrive ? selected->media : MediaClass::Unknown;
    guards.preflightPassed = hasDrive;
    guards.demoMode = demoMode_;
    return guards;
}

UiState MainWindow::CurrentUiState() const {
    UiState uiState = UiState::Idle;
    switch (controller_.State()) {
        case OperationState::Idle: uiState = UiState::Idle; break;
        case OperationState::Analyzing: uiState = UiState::Analyzing; break;
        case OperationState::Defragmenting: uiState = UiState::Defragmenting; break;
        case OperationState::Paused: uiState = UiState::Paused; break;
        case OperationState::Error: uiState = UiState::Error; break;
        case OperationState::SsdAnalysisOnly: uiState = UiState::SsdAnalysisOnly; break;
        case OperationState::Demo: uiState = UiState::Demo; break;
        case OperationState::NotElevated: uiState = isElevated_ ? UiState::Idle : UiState::NotElevated; break;
    }
    if (demoMode_ && uiState == UiState::Idle) uiState = UiState::Demo;
    return uiState;
}

std::string MainWindow::CurrentStateSentence() const {
    switch (CurrentUiState()) {
        case UiState::NotElevated: return std::string(StringTable::Lookup("IDS_ELEVATION_REQUIRED"));
        case UiState::Analyzing: return std::string(StringTable::Lookup("IDS_STATE_ANALYZING"));
        case UiState::Defragmenting: return std::string(StringTable::Lookup("IDS_STATE_DEFRAGMENTING"));
        case UiState::Paused: return std::string(StringTable::Lookup("IDS_STATE_PAUSED"));
        case UiState::Error: return std::string(StringTable::Lookup("IDS_OP_FAILED"));
        case UiState::SsdAnalysisOnly: return std::string(StringTable::Lookup("IDS_SSD_ANALYZE_ONLY"));
        case UiState::Demo: return std::string(StringTable::Lookup("IDS_DEMO_BANNER"));
        case UiState::Idle: break;
    }
    return std::string(StringTable::Lookup("IDS_STATE_IDLE"));
}

void MainWindow::CreateTrayIcon() {
    if (trayAdded_) return;
    // The original asset from the P1-T09 register, loaded from disk: this build does not run
    // a resource compiler, so the icon lives next to the executable rather than inside it.
    wchar_t exePath[MAX_PATH]{};
    ::GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    const std::filesystem::path exeDir = std::filesystem::path(exePath).parent_path();
    const int cx = ::GetSystemMetrics(SM_CXSMICON);
    const int cy = ::GetSystemMetrics(SM_CYSMICON);
    for (const auto& candidate : {exeDir / "res" / "assets" / "auralite.ico", exeDir / "auralite.ico"}) {
        trayIcon_ = static_cast<HICON>(::LoadImageW(nullptr, candidate.c_str(), IMAGE_ICON, cx, cy,
                                                    LR_LOADFROMFILE | LR_SHARED));
        if (trayIcon_ != nullptr) break;
    }
    if (trayIcon_ == nullptr) trayIcon_ = ::LoadIconW(nullptr, IDI_APPLICATION);

    trayData_ = NOTIFYICONDATAW{};
    trayData_.cbSize = sizeof(trayData_);
    trayData_.hWnd = hwnd_;
    trayData_.uID = kTrayIconId;
    trayData_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    trayData_.uCallbackMessage = WM_AURALITE_TRAY;
    trayData_.hIcon = trayIcon_;
    const std::wstring tip = Win32Platform::Utf8ToWide(
        TrayMenuModel::Tooltip(RedactPaths(CurrentStateSentence())));
    CopyWideBuffer(trayData_.szTip, tip);
    trayAdded_ = ::Shell_NotifyIconW(NIM_ADD, &trayData_) != FALSE;
}

void MainWindow::UpdateTrayIcon() {
    if (!trayAdded_) return;
    const std::wstring tip = Win32Platform::Utf8ToWide(
        TrayMenuModel::Tooltip(RedactPaths(CurrentStateSentence())));
    CopyWideBuffer(trayData_.szTip, tip);
    trayData_.uFlags = NIF_TIP | NIF_ICON;
    ::Shell_NotifyIconW(NIM_MODIFY, &trayData_);
}

void MainWindow::DestroyTrayIcon() {
    if (!trayAdded_) return;
    ::Shell_NotifyIconW(NIM_DELETE, &trayData_);
    trayAdded_ = false;
}

void MainWindow::ShowTrayBalloon(const NotificationMessage& message) {
    // Belt and braces: the arguments are already redacted, and this refuses to show anything
    // that still looks like a path. Acceptance 2 is a property of the message, not a promise.
    if (ContainsPathLike(message.body) || ContainsPathLike(message.titleKey)) return;
    if (!trayAdded_) CreateTrayIcon();
    if (!trayAdded_) return;
    const std::wstring title = Win32Platform::Utf8ToWide(std::string(StringTable::Lookup(message.titleKey)));
    const std::wstring body = Win32Platform::Utf8ToWide(message.body);
    CopyWideBuffer(trayData_.szInfoTitle, title);
    CopyWideBuffer(trayData_.szInfo, body);
    trayData_.dwInfoFlags = message.severity == NotificationSeverity::Error
                                ? NIIF_ERROR
                                : (message.severity == NotificationSeverity::Warning ? NIIF_WARNING : NIIF_INFO);
    trayData_.uFlags = NIF_INFO;
    trayData_.uTimeout = 10000; // ignored since Vista, kept for Windows 7 compatibility
    ::Shell_NotifyIconW(NIM_MODIFY, &trayData_);
}

void MainWindow::NotifyOutcome(const OutcomeInputs& inputs, const NotificationContext& context) {
    // Local time decides quiet hours; the message itself is built from identifiers only.
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    const NotificationMessage message = notifications_.Notify(inputs, context, local.tm_hour);
    if (!message.balloonSuppressed) ShowTrayBalloon(message);
    // The in-window equivalent exists for every outcome, including the silenced ones.
    const std::wstring inWindow = Win32Platform::Utf8ToWide(RedactPaths(message.inWindowText));
    ::SendMessageW(hwndStatus_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(inWindow.c_str()));
    UpdateTrayIcon();
}

void MainWindow::ShowTrayMenu() {
    // A standard popup menu with real text items: that is what makes the tray menu reachable
    // by keyboard and readable by UI Automation. Owner-drawn items would lose both.
    const auto entries = TrayMenuModel::Build(CurrentUiState(), CurrentGuards());
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    for (const auto& entry : entries) {
        if (entry.separatorBefore) ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        const std::wstring label = Win32Platform::Utf8ToWide(entry.label);
        ::AppendMenuW(menu, MF_STRING | (entry.enabled ? MF_ENABLED : MF_GRAYED),
                      static_cast<UINT_PTR>(entry.command), label.c_str());
    }
    POINT cursor{};
    ::GetCursorPos(&cursor);
    // Without SetForegroundWindow the menu stays behind other windows; without the trailing
    // WM_NULL it can fail to close. Both are the documented tray-menu protocol.
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                          cursor.x, cursor.y, 0, hwnd_, nullptr);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    ::DestroyMenu(menu);
    switch (static_cast<TrayCommand>(command)) {
        case TrayCommand::Open:
            ::ShowWindow(hwnd_, SW_RESTORE);
            ::ShowWindow(hwnd_, SW_SHOW);
            ::SetForegroundWindow(hwnd_);
            break;
        case TrayCommand::Analyze: StartOperation(DefragMode::Analyze, false); break;
        case TrayCommand::Defrag: StartOperation(DefragMode::FullDefrag, false); break;
        case TrayCommand::Pause: ::SendMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(IDM_ACTION_PAUSE, 0), 0); break;
        case TrayCommand::Resume: ::SendMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(IDM_ACTION_RESUME, 0), 0); break;
        case TrayCommand::Stop: ::SendMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(IDM_ACTION_STOP, 0), 0); break;
        case TrayCommand::Settings: ShowSettingsDialog(); break;
        case TrayCommand::History: ShowHistoryDialog(); break;
        case TrayCommand::Exit: ::DestroyWindow(hwnd_); break;
        default: break;  // the user dismissed the menu
    }
}

void MainWindow::HandleTrayMessage(LPARAM lParam) {
    switch (LOWORD(lParam)) {
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case NIN_SELECT:
        case NIN_KEYSELECT:  // Enter or Space on a focused tray icon
            ::ShowWindow(hwnd_, SW_RESTORE);
            ::ShowWindow(hwnd_, SW_SHOW);
            ::SetForegroundWindow(hwnd_);
            return;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:  // Shift+F10 on a focused tray icon
            ShowTrayMenu();
            return;
        default:
            return;
    }
}

std::int64_t MainWindow::StartupElapsedMs() const {
    if (startupOrigin_ == std::chrono::steady_clock::time_point{}) return 0;
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                 startupOrigin_)
        .count();
}

void MainWindow::LogStartupSummary() {
    // One line, once, in the structured log and in the debugger output: the acceptance
    // number has to be readable on the machine it was measured on.
    const std::string summary = startup_.Summary();
    LogEvent ev{};
    ev.tsUtc = StructuredLogger::CurrentUtcIso8601();
    ev.level = startup_.WithinBudget(StartupClass::ReferenceHw1) ? LogLevel::Info : LogLevel::Warn;
    ev.messageKey = "IDS_STARTUP_SUMMARY";
    ev.arguments = {summary};
    ev.durationMs = static_cast<std::uint64_t>(startup_.TotalMs());
    logger_.Log(std::move(ev));
    const std::wstring wide = Win32Platform::Utf8ToWide(summary) + L"\n";
    ::OutputDebugStringW(wide.c_str());
    if (const auto* slowest = startup_.Slowest()) {
        const std::wstring slow = L"startup: slowest stage was '" +
                                  Win32Platform::Utf8ToWide(slowest->name) + L"' at " +
                                  std::to_wstring(slowest->deltaMs) + L" ms\n";
        ::OutputDebugStringW(slow.c_str());
    }
}

int MainWindow::DpiPercentFor(HINSTANCE hInst) const {
    // Before the window exists there is no DPI to ask it for; the system-wide value is the
    // best available answer, and Relayout corrects it from GetDpiForWindow straight after.
    (void)hInst;
    const UINT dpi = ::GetDpiForSystem();
    return std::max(50, ::MulDiv(static_cast<int>(dpi != 0 ? dpi : 96), 100, 96));
}

void MainWindow::EnforceMinimumSize() {
    RECT client{};
    ::GetClientRect(hwnd_, &client);
    const int clientWidth = static_cast<int>(client.right - client.left);
    const int clientHeight = static_cast<int>(client.bottom - client.top);
    const SizePx minimum = ShellMinimumSize(DpiPercent(), ShellStrings());
    if (clientWidth >= minimum.width && clientHeight >= minimum.height) return;
    RECT frame{0, 0, std::max(minimum.width, clientWidth), std::max(minimum.height, clientHeight)};
    ::AdjustWindowRectEx(&frame, static_cast<DWORD>(::GetWindowLongPtrW(hwnd_, GWL_STYLE)),
                         ::GetMenu(hwnd_) != nullptr,
                         static_cast<DWORD>(::GetWindowLongPtrW(hwnd_, GWL_EXSTYLE)));
    ::SetWindowPos(hwnd_, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    Relayout(currentDpi_);
}

int MainWindow::DpiPercent() const {
    // Windows reports 96/120/144/192 for 100/125/150/200%; anything else is rounded to the
    // nearest whole percent and the model scales from there.
    const int dpi = static_cast<int>(currentDpi_ != 0 ? currentDpi_ : 96);
    return std::max(50, ::MulDiv(dpi, 100, 96));
}

ShellContent MainWindow::ShellStrings() const {
    ShellContent content = ShellContent::FromStringTable(100);
    // P6-T12: one string decides whether the banner exists. While demo mode is on it is set
    // on every paint, in every state and on both tabs, which is what "persistent" means here.
    if (demoMode_) content.bannerText = DemoBannerFor(demoScenario_).FullText();
    return content;
}

void MainWindow::Relayout(UINT dpi) {
    currentDpi_ = dpi;
    RECT rc{};
    ::GetClientRect(hwnd_, &rc);
    const int w = std::max(0, static_cast<int>(rc.right - rc.left));
    const int h = std::max(0, static_cast<int>(rc.bottom - rc.top));

    // P6-T01: one model decides where everything goes; the window only moves rectangles.
    // The status bar is still a real control, so it sizes itself first and the model takes
    // its height rather than guessing it.
    ::SendMessageW(hwndStatus_, WM_SIZE, 0, 0);
    RECT stRc{};
    ::GetWindowRect(hwndStatus_, &stRc);
    const int statusH = std::max(0, static_cast<int>(stRc.bottom - stRc.top));

    ShellMetrics metrics{};
    metrics.statusBarDip = statusH > 0 ? ::MulDiv(statusH, 100, std::max(1, DpiPercent())) : metrics.statusBarDip;
    lastLayout_ = LayoutShell(w, h, DpiPercent(), ShellStrings(), metrics);

    ::MoveWindow(hwndDriveList_, lastLayout_.driveList.left, lastLayout_.driveList.top,
                 std::max(1, lastLayout_.driveList.Width()), std::max(1, lastLayout_.driveList.Height()), TRUE);
    ::MoveWindow(hwndTabs_, lastLayout_.tabs.left, lastLayout_.tabs.top,
                 std::max(1, lastLayout_.tabs.Width()), std::max(1, lastLayout_.tabs.Height()), TRUE);
    ::MoveWindow(hwndFileList_, lastLayout_.content.left, lastLayout_.content.top,
                 std::max(1, lastLayout_.content.Width()), std::max(1, lastLayout_.content.Height()), TRUE);
    ::MoveWindow(hwndMapTable_, lastLayout_.content.left, lastLayout_.content.top,
                 std::max(1, lastLayout_.content.Width()), std::max(1, lastLayout_.content.Height()), TRUE);

    const bool showFileList = activeTab_ == 1;
    ::ShowWindow(hwndFileList_, showFileList ? SW_SHOW : SW_HIDE);
    ::ShowWindow(hwndMapTable_, (!showFileList && mapTableVisible_) ? SW_SHOW : SW_HIDE);
    lastLayout_.fileListVisible = activeTab_ == 1;
    renderer_.Resize(static_cast<UINT>(std::max(1, lastLayout_.content.Width())),
                     static_cast<UINT>(std::max(1, lastLayout_.content.Height())));
}

void MainWindow::RefreshVolumeList(bool force) {
    std::vector<VolumeProbe> probes;
    if (demoMode_) {
        // P6-T12: the row says which scenario produced it. A simulated volume that looks
        // exactly like a real one is the failure this whole task exists to prevent.
        if (demoScenario_.id.empty()) demoScenario_ = BuiltinDemoCatalogue().front();
        VolumeProbe demo{};
        demo.id = "SIM-" + demoScenario_.id;
        demo.label = StringTable::Format("IDS_DEMO_DRIVE_LABEL", {demoScenario_.id});
        demo.fsName = "NTFS";
        demo.media = demoScenario_.media;
        demo.totalBytes = demoScenario_.clusters * 4096ULL;
        demo.freeBytes = demo.totalBytes / 2;
        demo.fragPct = 42.0;
        probes.push_back(std::move(demo));
    } else {
        VolumeId analysedVolume;
        double analysedFragPct = -1.0;
        {
            std::lock_guard lock(stateMutex_);
            analysedVolume = analysedVolume_;
            analysedFragPct = analysedFragPct_;
        }
        RealMediaDetector det;
        for (const auto& v : Win32Platform::EnumerateVolumes()) {
            VolumeProbe probe{};
            probe.id = v.id;
            probe.label = v.label;
            probe.fsName = v.fsName;
            probe.totalBytes = v.totalBytes;
            probe.freeBytes = v.freeBytes;
            probe.readOnly = v.isReadOnly;
            probe.media = det.Classify(v.id);
            // The fragmentation column means "as of the last analysis of this volume";
            // a figure from another volume would be a lie.
            probe.fragPct = (v.id == analysedVolume) ? analysedFragPct : -1.0;
            probes.push_back(std::move(probe));
        }
    }

    const bool changed = driveModel_.Apply(probes);
    if (!changed && !force) return; // a poll that found nothing new must not repaint

    ListView_DeleteAllItems(hwndDriveList_);
    const auto& rows = driveModel_.Rows();
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const DriveRow& d = rows[static_cast<std::size_t>(i)];
        std::wstring col0 = Win32Platform::Utf8ToWide(d.displayName);
        std::wstring col1 = Win32Platform::Utf8ToWide(d.fsName.empty() ? "-" : d.fsName);
        std::wstring col2 = Win32Platform::Utf8ToWide(DriveListModel::MediaText(d.media));
        std::wstring col3 = Win32Platform::Utf8ToWide(FormatByteSize(d.totalBytes));
        std::wstring col4 = Win32Platform::Utf8ToWide(DriveListModel::FreePercentText(d));
        std::wstring col5 = Win32Platform::Utf8ToWide(DriveListModel::PercentText(d.fragPct));
        std::wstring col6 = Win32Platform::Utf8ToWide(std::string(StringTable::Lookup(d.statusKey)));

        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = i;
        item.pszText = col0.data();
        ListView_InsertItem(hwndDriveList_, &item);
        ListView_SetItemText(hwndDriveList_, i, 1, col1.data());
        ListView_SetItemText(hwndDriveList_, i, 2, col2.data());
        ListView_SetItemText(hwndDriveList_, i, 3, col3.data());
        ListView_SetItemText(hwndDriveList_, i, 4, col4.data());
        ListView_SetItemText(hwndDriveList_, i, 5, col5.data());
        ListView_SetItemText(hwndDriveList_, i, 6, col6.data());
    }

    selectedDriveIndex_ = driveModel_.SelectedIndex();
    if (selectedDriveIndex_ >= 0) {
        ListView_SetItemState(hwndDriveList_, selectedDriveIndex_, LVIS_SELECTED, LVIS_SELECTED);
        ListView_EnsureVisible(hwndDriveList_, selectedDriveIndex_, FALSE);
    }
}

void MainWindow::UpdateActionStates() {
    const DriveRow* selected = driveModel_.SelectedRow();
    const bool hasDrive = selected != nullptr && selected->selectable;
    const MediaClass mc = hasDrive ? selected->media : MediaClass::Unknown;

    // §7.5 in one place. The controller's state is the truth; the extra guards are
    // what makes an action legal before an operation has even started.
    UiGuards guards{};
    guards.elevated = isElevated_;
    guards.media = mc;
    guards.preflightPassed = hasDrive; // the real pre-flight runs inside StartOperation

    UiState uiState = UiState::Idle;
    switch (controller_.State()) {
        case OperationState::Idle: uiState = UiState::Idle; break;
        case OperationState::Analyzing: uiState = UiState::Analyzing; break;
        case OperationState::Defragmenting: uiState = UiState::Defragmenting; break;
        case OperationState::Paused: uiState = UiState::Paused; break;
        case OperationState::Error: uiState = UiState::Error; break;
        case OperationState::SsdAnalysisOnly: uiState = UiState::SsdAnalysisOnly; break;
        case OperationState::Demo: uiState = UiState::Demo; break;
        case OperationState::NotElevated: uiState = isElevated_ ? UiState::Idle : UiState::NotElevated; break;
    }
    if (demoMode_ && uiState == UiState::Idle) uiState = UiState::Demo;

    auto setItem = [&](UINT id, bool enabled) {
        ::EnableMenuItem(hMenu_, id, MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED));
    };
    auto allowed = [&](UiAction action, bool needsVolume) {
        if (needsVolume && !hasDrive) return false;
        return UiStateMachine::IsActionEnabled(action, uiState, guards);
    };

    setItem(IDM_ACTION_ANALYZE, allowed(UiAction::Analyze, true));
    setItem(IDM_ACTION_DRY_RUN, allowed(UiAction::Analyze, true));
    setItem(IDM_ACTION_DEFRAG, allowed(UiAction::Defrag, true));
    setItem(IDM_ACTION_QUICK, allowed(UiAction::QuickDefrag, true));
    setItem(IDM_ACTION_FREE_SPACE, allowed(UiAction::DefragFreeSpace, true));
    setItem(IDM_ACTION_MOVE_LARGE, allowed(UiAction::MoveLargeFilesToEnd, true));
    setItem(IDM_ACTION_MFT_OPT, allowed(UiAction::MftOptimize, true));
    setItem(IDM_ACTION_PAUSE, allowed(UiAction::Pause, false));
    setItem(IDM_ACTION_RESUME, allowed(UiAction::Resume, false));
    setItem(IDM_ACTION_STOP, allowed(UiAction::Stop, false));
    // The tooltip is the same sentence the status bar shows, so the two cannot disagree.
    if (trayAdded_) UpdateTrayIcon();
}

void MainWindow::StartOperation(DefragMode mode, bool dryRun) {
    const DriveRow* selected = driveModel_.SelectedRow();
    if (selected == nullptr || !selected->selectable) return;
    if (worker_.joinable()) worker_.join();

    cancelToken_.Reset();
    const DriveRow target = *selected;
    driveModel_.SetBusyVolume(target.id);
    const bool isDemo = demoMode_;

    worker_ = std::thread([this, target, mode, dryRun, isDemo]() {
        UiProgressSink sink(hwnd_, stateMutex_, latestProgress_);
        PlanOptions opts{};
        opts.mode = mode;
        opts.dryRun = dryRun;
        opts.fullDefragThresholdPct = config_.fullDefragThresholdPct;

        AnalysisSnapshot beforeSnap{};
        AnalysisSnapshot afterSnap{};
        const auto startedAt = std::chrono::system_clock::now();

        if (isDemo) {
            // P6-T12: the run is the scenario the user picked. The seed and the file layout
            // come from it, so two runs of the same scenario produce the same map.
            const ScenarioSpec sc = demoScenario_.ToSpec();
            auto emuRes = BuildEmulatorFromScenario(sc);
            if (emuRes) {
                auto& emu = *emuRes.Value();
                BinaryJournal journal(std::filesystem::temp_directory_path() / "auralite-demo.journal");
                auto runResult = controller_.RunOperation(emu, emu, opts, sink, journal, cancelToken_, true,
                                                          &beforeSnap, &afterSnap);
                RecordHistoryEntry(target.id, mode, dryRun, isDemo, startedAt, beforeSnap, afterSnap, runResult);
            }
        } else {
            auto ntfs = std::make_shared<RealNtfsBackend>(target.id);
            NtfsVolumeProxy vp(ntfs);
            NtfsFsProxy fp(ntfs);
            BinaryJournal journal(std::filesystem::temp_directory_path() / "auralite-live.journal");
            auto runResult = controller_.RunOperation(vp, fp, opts, sink, journal, cancelToken_, isElevated_,
                                                      &beforeSnap, &afterSnap);
            RecordHistoryEntry(target.id, mode, dryRun, isDemo, startedAt, beforeSnap, afterSnap, runResult);
        }

        const auto& finalSnap = (mode == DefragMode::Analyze || dryRun) ? beforeSnap : afterSnap;
        double volumeFragPct = -1.0;
        if (!isDemo && !finalSnap.files.empty()) {
            // The drive list shows "as of the last analysis"; a percentage from another
            // volume would be a lie, so it is stamped with the volume it belongs to.
            volumeFragPct = StatisticsEngine::ComputeBeforeAfter(beforeSnap, finalSnap).volumeFragBeforePct;
        }
        {
            std::lock_guard lock(stateMutex_);
            latestAnalysis_ = finalSnap;
            latestGrid_ = ClusterAggregator::BuildGrid(finalSnap, config_.mapCols, config_.mapRows);
            if (!isDemo && volumeFragPct >= 0.0) {
                analysedVolume_ = target.id;
                analysedFragPct_ = volumeFragPct;
            }
        }
        ::PostMessageW(hwnd_, WM_AURALITE_OP_DONE, 0, 0);
    });
    UpdateActionStates();
}

void MainWindow::RecordHistoryEntry(const VolumeId& volume, DefragMode mode, bool dryRun, bool demo,
                                    std::chrono::system_clock::time_point startedAt,
                                    const AnalysisSnapshot& before, const AnalysisSnapshot& after,
                                    const Result<ExecutionOutcome>& runResult) {
    OperationRecord record{};
    record.startedAtEpochSeconds =
        std::chrono::duration_cast<std::chrono::seconds>(startedAt.time_since_epoch()).count();
    record.volumeId = volume;
    record.mode = ModeName(mode);
    record.dryRun = dryRun;
    record.demo = demo;
    record.durationMs = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now() - startedAt)
            .count());
    if (!before.files.empty() || before.summary.totalFiles > 0) {
        const BeforeAfterReport report = StatisticsEngine::ComputeBeforeAfter(before, after);
        record.fragBeforePct = report.volumeFragBeforePct;
        record.fragAfterPct = report.volumeFragAfterPct;
    }
    if (runResult) {
        const ExecutionOutcome& outcome = runResult.Value();
        record.moves = outcome.stepsCompleted;
        record.skips = outcome.stepsSkipped + outcome.planSkips.size() + outcome.runtimeSkips.size();
        record.bytesMoved = outcome.bytesMoved;
        record.error = ErrorCode::Ok;
    } else {
        record.error = runResult.Error().code;
    }
    // P6-T10: the same outcome drives the balloon and the in-window sentence. A refused
    // policy or a cancellation is classified as itself, not as a failure: nothing broke.
    OutcomeInputs inputs{};
    inputs.dryRun = dryRun;
    inputs.demo = demo;
    inputs.stepsCompleted = record.moves;
    inputs.stepsSkipped = record.skips;
    if (!runResult) {
        const ErrorCode code = runResult.Error().code;
        if (code == ErrorCode::E_INTERNAL_CANCELLED) {
            inputs.cancelled = true;
        } else if (code == ErrorCode::E_PREFLIGHT_SSD_BLOCKED ||
                   code == ErrorCode::E_INTERNAL_POLICY_VIOLATION) {
            inputs.refusedPolicy = true;
        } else {
            inputs.error = code;
        }
    }
    NotificationContext context{};
    context.volumeId = record.volumeId;
    context.moves = record.moves;
    context.skips = record.skips;
    context.durationMs = record.durationMs;

    {
        std::lock_guard lock(stateMutex_);
        history_.Append(std::move(record));
        // A-17 applies on every write, not only at start-up: a long session must not grow
        // its history past the configured limit.
        const std::int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count();
        history_.ApplyRetention(static_cast<int>(config_.logRetentionDays), config_.maxHistoryOperations, now);
        (void)history_.SaveToFile(HistoryFilePath());
    }
    NotifyOutcome(inputs, context);
}

void MainWindow::PopulateFileList() {
    {
        std::lock_guard lock(stateMutex_);
        fileModel_.SetFiles(latestAnalysis_.files);
    }
    fileModel_.SetFilter(fileFilter_);
    fileModel_.Sort(sortColumn_, sortAscending_);
    // The control is told how many rows exist, not handed the rows: 250,000 files
    // would otherwise be 250,000 list items, five strings and an allocation each.
    ListView_SetItemCountEx(hwndFileList_, static_cast<int>(fileModel_.RowCount()), LVSICF_NOSCROLL);
    ::InvalidateRect(hwndFileList_, nullptr, FALSE);
}

void MainWindow::SortFileList(int columnIndex) {
    FileSortColumn column = FileSortColumn::Name;
    switch (columnIndex) {
        case 0: column = FileSortColumn::Name; break;
        case 1: column = FileSortColumn::Fragments; break;
        case 2: column = FileSortColumn::Size; break;
        case 3: column = FileSortColumn::State; break;
        case 4: column = FileSortColumn::Path; break;
        default: return;
    }
    if (column == sortColumn_) {
        sortAscending_ = !sortAscending_;
    } else {
        sortColumn_ = column;
        sortAscending_ = true;
    }
    fileModel_.Sort(sortColumn_, sortAscending_);
    ListView_SetItemCountEx(hwndFileList_, static_cast<int>(fileModel_.RowCount()), LVSICF_NOSCROLL);
    ::InvalidateRect(hwndFileList_, nullptr, TRUE);
}

void MainWindow::OnFileListGetDispInfo(NMLVDISPINFOW* info) {
    if ((info->item.mask & LVIF_TEXT) == 0) return;
    const std::size_t row = static_cast<std::size_t>(info->item.iItem);
    const FileEntry& f = fileModel_.Row(row);
    switch (info->item.iSubItem) {
        case 0: cellText_ = Win32Platform::Utf8ToWide(f.name); break;
        case 1: cellText_ = std::to_wstring(f.fragmentCount); break;
        case 2: cellText_ = Win32Platform::Utf8ToWide(FormatByteSize(f.sizeBytes)); break;
        case 3: cellText_ = FileStateLabel(f.state); break;
        default: cellText_ = Win32Platform::Utf8ToWide(f.path); break;
    }
    info->item.pszText = cellText_.data();
    info->item.cchTextMax = static_cast<int>(cellText_.size());
}

void MainWindow::ToggleFragmentFilter() {
    fileFilter_.fragmentedOnly = !fileFilter_.fragmentedOnly;
    fileModel_.SetFilter(fileFilter_);
    ListView_SetItemCountEx(hwndFileList_, static_cast<int>(fileModel_.RowCount()), LVSICF_NOSCROLL);
    ::CheckMenuItem(hMenu_, IDM_VIEW_FILTER_FRAGMENTED,
                    MF_BYCOMMAND | (fileFilter_.fragmentedOnly ? MF_CHECKED : MF_UNCHECKED));
    ::InvalidateRect(hwndFileList_, nullptr, TRUE);
}


namespace {

RgbColor FromColorRef(COLORREF c) {
    return RgbColor{GetRValue(c), GetGValue(c), GetBValue(c)};
}

SystemThemeColors ReadSystemThemeColors() {
    SystemThemeColors colors{};
    colors.window = FromColorRef(::GetSysColor(COLOR_WINDOW));
    colors.windowText = FromColorRef(::GetSysColor(COLOR_WINDOWTEXT));
    colors.highlight = FromColorRef(::GetSysColor(COLOR_HIGHLIGHT));
    colors.highlightText = FromColorRef(::GetSysColor(COLOR_HIGHLIGHTTEXT));
    colors.grayText = FromColorRef(::GetSysColor(COLOR_GRAYTEXT));
    colors.buttonFace = FromColorRef(::GetSysColor(COLOR_BTNFACE));
    colors.buttonText = FromColorRef(::GetSysColor(COLOR_BTNTEXT));
    return colors;
}

bool SystemHighContrastActive() {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) == FALSE) return false;
    return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

} // namespace

void MainWindow::ApplyRuntimeTheme(ThemeMode mode) {
    // P6-T09: one snapshot, one commit, one repaint. There is no moment in which half the
    // window shows the new theme, which is what "0 flicker" amounts to in code.
    themeRuntime_.RegisterSurfaces(ThemedSurfaces().size());
    const ThemeApplyPlan plan = themeRuntime_.Apply(mode, SystemHighContrastActive(), ReadSystemThemeColors());
    palette_ = themeRuntime_.Current();
    if (plan.repaintRequests > 0) {
        ::InvalidateRect(hwnd_, nullptr, TRUE);
        // Non-flicker double buffering for the custom-drawn map pane.
        ::UpdateWindow(hwnd_);
    }
}

void MainWindow::RefreshFromSystemTheme() {
    // The user changed the high-contrast flag or a system colour while we were running.
    ApplyRuntimeTheme(config_.theme);
}

void MainWindow::SwitchTheme(ThemeMode mode) {
    config_.theme = mode;
    ApplyRuntimeTheme(mode);
}

void MainWindow::ToggleDemoMode() {
    demoMode_ = !demoMode_;
    if (demoMode_ && demoScenario_.id.empty()) {
        // Turning the mode on without having chosen a scenario runs the first one rather than
        // nothing: an empty simulation that shows an empty map reads as a broken program.
        demoCatalogue_ = LoadDemoCatalogue();
        if (demoCatalogue_.empty()) demoCatalogue_ = BuiltinDemoCatalogue();
        if (!demoCatalogue_.empty()) demoScenario_ = demoCatalogue_.front();
    }
    ::CheckMenuItem(hMenu_, IDM_TOOLS_DEMO_MODE, MF_BYCOMMAND | (demoMode_ ? MF_CHECKED : MF_UNCHECKED));
    RefreshVolumeList(true);
    UpdateActionStates();
    Relayout(currentDpi_); // the banner band appears or disappears
    const std::wstring status = demoMode_
        ? Win32Platform::Utf8ToWide(std::string(StringTable::Lookup("IDS_DEMO_STATUS")))
        : Win32Platform::Utf8ToWide(std::string(StringTable::Lookup("IDS_STATE_IDLE")));
    ::SendMessageW(hwndStatus_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(status.c_str()));
    ::InvalidateRect(hwnd_, nullptr, TRUE);
}

void MainWindow::ExportPng() {
    std::lock_guard lock(stateMutex_);
    auto res = WicPngExporter::ExportClusterMapPng(
        std::filesystem::temp_directory_path() / "auralite-map.png",
        latestGrid_, palette_, 1920, 1080, static_cast<double>(currentDpi_));
    ::MessageBoxW(hwnd_, res ? L"Exported PNG map." : L"PNG export failed.", L"AuraLite-Defrag", MB_OK);
}

void MainWindow::ExportCsv() {
    std::lock_guard lock(stateMutex_);
    const std::string csv = CsvExporter::BuildFileListCsv(latestAnalysis_);
    auto res = CsvExporter::WriteFileAtomic(std::filesystem::temp_directory_path() / "auralite-files.csv", csv);
    ::MessageBoxW(hwnd_, res ? L"Exported CSV file list." : L"CSV export failed.", L"AuraLite-Defrag", MB_OK);
}

void MainWindow::ShowAboutDialog() {
    ::MessageBoxW(hwnd_,
                  L"AuraLite-Defrag v1.0.0\nApache-2.0 License\nNative C++20/Win32 NTFS Online Defragmenter",
                  L"About AuraLite-Defrag", MB_OK | MB_ICONINFORMATION);
}


namespace {

// ---- P6-T05: file detail dialog -------------------------------------------
//
// One dialog at a time, so its state is file-scope rather than a member: the window
// procedure is a plain function and the dialog does not outlive ShowFileDetail().
struct FileDetailDialogState {
    HWND hwnd{nullptr};
    HWND header{nullptr};
    HWND list{nullptr};
    HWND refresh{nullptr};
    HWND close{nullptr};
    FileEntry file{};
    FileDetail detail{};
    VolumeId volume{};
    bool demo{false};
};

FileDetailDialogState g_fileDetail{};

COLORREF ToColorRef(RgbColor c) {
    return RGB(c.r, c.g, c.b);
}

std::wstring DetailHeaderText() {
    const FileDetail& d = g_fileDetail.detail;
    std::wstring text = Win32Platform::Utf8ToWide(d.name);
    text += L"\r\n";
    text += Win32Platform::Utf8ToWide(d.path);
    text += L"\r\nSize: ";
    text += Win32Platform::Utf8ToWide(FormatByteSize(d.sizeBytes));
    text += L"    Fragments: ";
    text += std::to_wstring(d.fragmentCount);
    text += L"    Extents: ";
    text += std::to_wstring(d.RowCount());
    text += L"    Clusters: ";
    text += std::to_wstring(d.totalClusters);
    text += L"\r\nType: ";
    text += Win32Platform::Utf8ToWide(std::string(TypeClassLabel(d.category)));
    text += L"    Source: ";
    text += (d.source == ExtentSource::LiveQuery) ? L"live query" : L"analysis snapshot";
    if (d.queryFailed) text += L" (live query refused by the volume)";
    if (!d.totalsMatch) text += L"\r\nWarning: extent total disagrees with the allocated cluster count.";
    if (!d.vcnContiguous) text += L"\r\nNote: VCNs are not contiguous (sparse, compressed or split stream).";
    return text;
}

void FillFileDetailDialog() {
    if (!g_fileDetail.hwnd) return;
    const std::wstring header = DetailHeaderText();
    ::SetWindowTextW(g_fileDetail.header, header.c_str());

    ListView_DeleteAllItems(g_fileDetail.list);
    const auto& rows = g_fileDetail.detail.extents;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const ExtentRow& r = rows[i];
        std::wstring vcn = std::to_wstring(r.startVcn);
        std::wstring lcn = std::to_wstring(r.startLcn);
        std::wstring count = std::to_wstring(r.clusterCount);
        if (!r.contiguousWithPrevious) vcn += L" *";

        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = vcn.data();
        ListView_InsertItem(g_fileDetail.list, &item);
        ListView_SetItemText(g_fileDetail.list, static_cast<int>(i), 1, lcn.data());
        ListView_SetItemText(g_fileDetail.list, static_cast<int>(i), 2, count.data());
    }
}

// Per-file refresh (P6-T05 "query/refresh"): asks the volume for the extent map of
// this file and rebuilds the rows from the answer. When the volume refuses - and on a
// real volume it may, an open-by-id handle is not always granted - the dialog keeps the
// snapshot rows and says so instead of showing an empty table.
void RefreshFileDetailFromVolume() {
    if (g_fileDetail.file.id == kInvalidFileId) return;
    std::vector<Extent> live;
    bool ok = false;
    if (g_fileDetail.demo) {
        ScenarioSpec sc{};
        sc.id = "GUI-DETAIL";
        sc.seed = 1001;
        sc.clusters = 16384;
        sc.fileCount = 120;
        sc.extentsPerFile = 5;
        auto emu = BuildEmulatorFromScenario(sc);
        if (emu) {
            auto res = emu.Value()->Extents(g_fileDetail.file.id);
            if (res) {
                live = res.Value();
                ok = true;
            }
        }
    } else {
        auto backend = std::make_shared<RealNtfsBackend>(g_fileDetail.volume);
        auto res = backend->Extents(g_fileDetail.file.id);
        if (res) {
            live = res.Value();
            ok = true;
        }
    }

    FileDetail rebuilt = BuildFileDetail(g_fileDetail.file, ok ? &live : nullptr);
    if (!ok) rebuilt.queryFailed = true;
    g_fileDetail.detail = std::move(rebuilt);
    FillFileDetailDialog();
}

void LayoutFileDetailDialog(int width, int height) {
    if (!g_fileDetail.hwnd) return;
    const int margin = 8;
    const int headerH = 96;
    const int buttonH = 26;
    const int buttonW = 110;
    ::MoveWindow(g_fileDetail.header, margin, margin, width - 2 * margin, headerH, TRUE);
    const int listTop = margin * 2 + headerH;
    const int listH = height - listTop - buttonH - margin * 3;
    ::MoveWindow(g_fileDetail.list, margin, listTop, width - 2 * margin, std::max(60, listH), TRUE);
    const int buttonY = height - buttonH - margin;
    ::MoveWindow(g_fileDetail.close, width - margin - buttonW, buttonY, buttonW, buttonH, TRUE);
    ::MoveWindow(g_fileDetail.refresh, width - margin - 2 * buttonW - margin, buttonY, buttonW, buttonH, TRUE);
}

LRESULT CALLBACK FileDetailWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            g_fileDetail.hwnd = hwnd;
            const DetailLayout layout = ComputeDetailLayout();
            g_fileDetail.header = ::CreateWindowExW(
                0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT,
                0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(IDC_DETAIL_HEADER), nullptr, nullptr);
            g_fileDetail.list = ::CreateWindowExW(
                WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"Extents",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(IDC_DETAIL_LIST), nullptr, nullptr);
            ListView_SetExtendedListViewStyle(g_fileDetail.list,
                                              LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.pszText = const_cast<LPWSTR>(L"Virtual cluster (VCN)");
            col.cx = layout.vcnCol;
            ListView_InsertColumn(g_fileDetail.list, 0, &col);
            col.pszText = const_cast<LPWSTR>(L"Logical cluster (LCN)");
            col.cx = layout.lcnCol;
            ListView_InsertColumn(g_fileDetail.list, 1, &col);
            col.pszText = const_cast<LPWSTR>(L"Clusters");
            col.cx = layout.countCol;
            ListView_InsertColumn(g_fileDetail.list, 2, &col);
            g_fileDetail.refresh = ::CreateWindowExW(
                0, L"BUTTON", L"&Refresh from volume", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(IDC_DETAIL_REFRESH), nullptr, nullptr);
            g_fileDetail.close = ::CreateWindowExW(
                0, L"BUTTON", L"&Close", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
            return 0;
        }
        case WM_SIZE:
            LayoutFileDetailDialog(LOWORD(lParam), HIWORD(lParam));
            return 0;
        case WM_GETMINMAXINFO: {
            // The minimum width comes from the same layout function the columns use, so
            // a 2x string expansion widens the dialog instead of clipping a column.
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            const DetailLayout wide = ComputeDetailLayout(2.0);
            mmi->ptMinTrackSize.x = std::max(kDetailDialogMinWidthPx, wide.totalWidth + 32);
            mmi->ptMinTrackSize.y = 360;
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IDC_DETAIL_REFRESH: RefreshFileDetailFromVolume(); return 0;
                case IDCANCEL: ::DestroyWindow(hwnd); return 0;
                default: break;
            }
            return 0;
        case WM_CLOSE:
            ::DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            g_fileDetail.hwnd = nullptr;
            return 0;
        default:
            break;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void MainWindow::ShowFileDetail(int rowIndex) {
    if (rowIndex < 0 || static_cast<std::size_t>(rowIndex) >= fileModel_.RowCount()) return;

    g_fileDetail = FileDetailDialogState{};
    g_fileDetail.file = fileModel_.Row(static_cast<std::size_t>(rowIndex));
    g_fileDetail.detail = BuildFileDetail(g_fileDetail.file);
    g_fileDetail.demo = demoMode_;
    if (const DriveRow* selected = driveModel_.SelectedRow()) {
        g_fileDetail.volume = selected->id;
    }

    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = FileDetailWndProc;
        wc.hInstance = hInst_;
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = L"AuraLiteFileDetail";
        ::RegisterClassExW(&wc);
        classRegistered = true;
    }

    const DetailLayout layout = ComputeDetailLayout(2.0);
    const int width = std::max(kDetailDialogMinWidthPx, layout.totalWidth + 32);
    const int height = 520;

    RECT parentRect{};
    ::GetWindowRect(hwnd_, &parentRect);
    const int x = parentRect.left + 60;
    const int y = parentRect.top + 60;

    ::CreateWindowExW(WS_EX_DLGMODALFRAME, L"AuraLiteFileDetail", L"File details",
                      WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CAPTION | WS_SYSMENU,
                      x, y, width, height, hwnd_, nullptr, hInst_, nullptr);
    if (!g_fileDetail.hwnd) return;

    FillFileDetailDialog();

    // Modal without DialogBox: the parent is disabled and this loop owns the queue
    // until the dialog window goes away.
    ::EnableWindow(hwnd_, FALSE);
    MSG msg{};
    bool quit = false;
    while (g_fileDetail.hwnd && ::IsWindow(g_fileDetail.hwnd)) {
        const BOOL got = ::GetMessageW(&msg, nullptr, 0, 0);
        if (got == 0 || got == -1) {
            quit = (got == 0 && msg.message == WM_QUIT);
            break;
        }
        if (!::IsDialogMessageW(g_fileDetail.hwnd, &msg)) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
    }
    ::EnableWindow(hwnd_, TRUE);
    ::SetActiveWindow(hwnd_);
    if (quit) ::PostQuitMessage(static_cast<int>(msg.wParam));
}


namespace {

// ---- P6-T07: settings dialog ----------------------------------------------
//
// The dialog is a generic form renderer over SettingsModel: the model knows the
// tabs, the fields, their ranges and their error keys, so this file only moves
// strings in and out of controls. That keeps the behaviour the plan asks for -
// exact round-trip, refused invalid values, 2x label expansion - testable in the
// portable suite instead of only on a machine with a screen.
constexpr UINT_PTR kSettingsTabIds = 0;

struct SettingsDialogState {
    HWND hwnd{nullptr};
    HWND tabs{nullptr};
    HWND status{nullptr};
    HWND ok{nullptr};
    HWND cancel{nullptr};
    SettingsModel model{};
    std::vector<HWND> tabControls;              // destroyed and rebuilt on tab change
    std::vector<std::pair<std::string, HWND>> fieldControls; // field id -> edit/checkbox/combo
    // Exclusions tab
    HWND excList{nullptr};
    HWND excPattern{nullptr};
    HWND excKind{nullptr};
    HWND excMin{nullptr};
    HWND excMax{nullptr};
    HWND excAdd{nullptr};
    HWND excRemove{nullptr};
    HWND excToggle{nullptr};
    int activeTab{0};
};

SettingsDialogState g_settings;

const wchar_t* SettingsTabTitle(int index) {
    switch (index) {
        case 0: return L"General";
        case 1: return L"Thresholds";
        case 2: return L"Exclusions";
        case 3: return L"Logging";
        case 4: return L"Appearance";
        case 5: return L"Notifications";
        case 6: return L"Scheduler";
        default: return L"";
    }
}

const wchar_t* ExclusionKindTitle(ExclusionKind kind) {
    switch (kind) {
        case ExclusionKind::Path: return L"Path or wildcard";
        case ExclusionKind::Extension: return L"File extension";
        case ExclusionKind::NameGlob: return L"File name only";
        case ExclusionKind::Category: return L"File type";
        case ExclusionKind::SizeRange: return L"Size range only";
    }
    return L"Path or wildcard";
}

void RefreshExclusionList() {
    if (!g_settings.excList) return;
    ::SendMessageW(g_settings.excList, LB_RESETCONTENT, 0, 0);
    const auto& rules = g_settings.model.Exclusions();
    for (std::size_t i = 0; i < rules.size(); ++i) {
        std::wstring row = rules[i].enabled ? L"[x] " : L"[ ] ";
        row += ExclusionKindTitle(rules[i].kind);
        row += L": ";
        row += Win32Platform::Utf8ToWide(rules[i].pattern);
        if (rules[i].minSizeBytes != 0 || rules[i].maxSizeBytes != 0) {
            row += L"  (size ";
            row += std::to_wstring(rules[i].minSizeBytes);
            row += L"..";
            row += std::to_wstring(rules[i].maxSizeBytes);
            row += L" bytes)";
        }
        ::SendMessageW(g_settings.excList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.c_str()));
    }
}

void DestroyTabControls() {
    for (HWND h : g_settings.tabControls) {
        if (h) ::DestroyWindow(h);
    }
    g_settings.tabControls.clear();
    g_settings.fieldControls.clear();
    g_settings.excList = nullptr;
    g_settings.excPattern = nullptr;
    g_settings.excKind = nullptr;
    g_settings.excMin = nullptr;
    g_settings.excMax = nullptr;
    g_settings.excAdd = nullptr;
    g_settings.excRemove = nullptr;
    g_settings.excToggle = nullptr;
}

void LayoutSettingsTab() {
    if (!g_settings.hwnd) return;
    RECT rc{};
    ::GetClientRect(g_settings.hwnd, &rc);
    const SettingsLayout layout = g_settings.model.Layout(2.0);
    const int margin = 12;
    const int rowH = 24;
    const int editW = layout.fieldColumn;
    int y = margin;
    const int labelW = std::max(120, layout.labelColumn);

    auto place = [&](HWND h, int x, int w, int h2) {
        ::MoveWindow(h, x, y, w, h2, TRUE);
    };

    if (g_settings.activeTab == static_cast<int>(SettingsTab::Exclusions)) {
        ::MoveWindow(g_settings.excList, margin, y, rc.right - 2 * margin, 150, TRUE);
        y += 158;
        int x = margin;
        ::MoveWindow(g_settings.excPattern, x, y, std::max<int>(120, static_cast<int>(rc.right / 3)), rowH, TRUE);
        x += std::max<int>(120, static_cast<int>(rc.right / 3)) + 8;
        ::MoveWindow(g_settings.excKind, x, y, std::max<int>(140, static_cast<int>(rc.right / 4)), 200, TRUE);
        y += rowH + 8;
        ::MoveWindow(g_settings.excMin, margin, y, 90, rowH, TRUE);
        ::MoveWindow(g_settings.excMax, margin + 100, y, 90, rowH, TRUE);
        y += rowH + 8;
        ::MoveWindow(g_settings.excAdd, margin, y, 90, rowH, TRUE);
        ::MoveWindow(g_settings.excToggle, margin + 98, y, 90, rowH, TRUE);
        ::MoveWindow(g_settings.excRemove, margin + 196, y, 90, rowH, TRUE);
        return;
    }

    const auto fields = g_settings.model.FieldsOnTab(static_cast<SettingsTab>(g_settings.activeTab));
    for (const SettingsField* f : fields) {
        auto label = ::CreateWindowExW(0, L"STATIC", Win32Platform::Utf8ToWide(f->label).c_str(),
                                       WS_CHILD | WS_VISIBLE | SS_LEFT, 0, 0, 10, 10, g_settings.hwnd,
                                       nullptr, nullptr, nullptr);
        g_settings.tabControls.push_back(label);
        ::MoveWindow(label, margin, y + 4, labelW, rowH, TRUE);
        HWND control = nullptr;
        if (f->kind == SettingsFieldKind::Bool) {
            control = ::CreateWindowExW(0, L"BUTTON", L"",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                        0, 0, 10, 10, g_settings.hwnd, nullptr, nullptr, nullptr);
            const bool checked = (f->value == "true");
            ::SendMessageW(control, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
        } else if (f->kind == SettingsFieldKind::Choice) {
            control = ::CreateWindowExW(0, L"COMBOBOX", L"",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                                        0, 0, 10, 200, g_settings.hwnd, nullptr, nullptr, nullptr);
            for (const auto& choice : f->choices) {
                const std::wstring text = Win32Platform::Utf8ToWide(choice);
                ::SendMessageW(control, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
                if (choice == f->value) {
                    const int idx = static_cast<int>(::SendMessageW(control, CB_GETCOUNT, 0, 0)) - 1;
                    ::SendMessageW(control, CB_SETCURSEL, idx, 0);
                }
            }
        } else if (f->kind == SettingsFieldKind::ReadOnly) {
            control = ::CreateWindowExW(0, L"STATIC", Win32Platform::Utf8ToWide(f->value).c_str(),
                                        WS_CHILD | WS_VISIBLE | SS_LEFT, 0, 0, 10, 10, g_settings.hwnd,
                                        nullptr, nullptr, nullptr);
        } else {
            control = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", Win32Platform::Utf8ToWide(f->value).c_str(),
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                        0, 0, 10, 10, g_settings.hwnd, nullptr, nullptr, nullptr);
        }
        g_settings.tabControls.push_back(control);
        if (!f->unit.empty()) {
            auto unit = ::CreateWindowExW(0, L"STATIC", Win32Platform::Utf8ToWide(f->unit).c_str(),
                                          WS_CHILD | WS_VISIBLE | SS_LEFT, 0, 0, 10, 10, g_settings.hwnd,
                                          nullptr, nullptr, nullptr);
            g_settings.tabControls.push_back(unit);
            ::MoveWindow(unit, margin + labelW + editW + 8, y + 4, 60, rowH, TRUE);
        }
        ::MoveWindow(control, margin + labelW + 8, y, editW, rowH + (f->kind == SettingsFieldKind::Choice ? 120 : 0), TRUE);
        if (f->kind != SettingsFieldKind::ReadOnly) {
            g_settings.fieldControls.emplace_back(f->id, control);
        }
        y += rowH + 10;
    }
}

void BuildSettingsTab() {
    if (!g_settings.hwnd) return;
    DestroyTabControls();
    if (g_settings.activeTab == static_cast<int>(SettingsTab::Exclusions)) {
        g_settings.excList = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY,
                                               0, 0, 10, 10, g_settings.hwnd, nullptr, nullptr, nullptr);
        g_settings.excPattern = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                                  0, 0, 10, 10, g_settings.hwnd, nullptr, nullptr, nullptr);
        g_settings.excKind = ::CreateWindowExW(0, L"COMBOBOX", L"",
                                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                                               0, 0, 10, 200, g_settings.hwnd, nullptr, nullptr, nullptr);
        for (ExclusionKind kind : {ExclusionKind::Path, ExclusionKind::Extension, ExclusionKind::NameGlob,
                                   ExclusionKind::Category, ExclusionKind::SizeRange}) {
            ::SendMessageW(g_settings.excKind, CB_ADDSTRING, 0,
                           reinterpret_cast<LPARAM>(ExclusionKindTitle(kind)));
        }
        ::SendMessageW(g_settings.excKind, CB_SETCURSEL, 1, 0);
        g_settings.excMin = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"0",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER,
                                              0, 0, 10, 10, g_settings.hwnd, nullptr, nullptr, nullptr);
        g_settings.excMax = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"0",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER,
                                              0, 0,10, 10, g_settings.hwnd, nullptr, nullptr, nullptr);
        g_settings.excAdd = ::CreateWindowExW(0, L"BUTTON", L"Add",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                              0, 0, 10, 10, g_settings.hwnd, reinterpret_cast<HMENU>(IDC_SETTINGS_EXC_ADD),
                                              nullptr, nullptr);
        g_settings.excToggle = ::CreateWindowExW(0, L"BUTTON", L"Enable/disable",
                                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                                 0, 0, 10, 10, g_settings.hwnd,
                                                 reinterpret_cast<HMENU>(IDC_SETTINGS_EXC_TOGGLE), nullptr, nullptr);
        g_settings.excRemove = ::CreateWindowExW(0, L"BUTTON", L"Remove",
                                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                                 0, 0, 10, 10, g_settings.hwnd,
                                                 reinterpret_cast<HMENU>(IDC_SETTINGS_EXC_REMOVE), nullptr, nullptr);
        g_settings.tabControls.push_back(g_settings.excList);
        g_settings.tabControls.push_back(g_settings.excPattern);
        g_settings.tabControls.push_back(g_settings.excKind);
        g_settings.tabControls.push_back(g_settings.excMin);
        g_settings.tabControls.push_back(g_settings.excMax);
        g_settings.tabControls.push_back(g_settings.excAdd);
        g_settings.tabControls.push_back(g_settings.excToggle);
        g_settings.tabControls.push_back(g_settings.excRemove);
        RefreshExclusionList();
    }
    LayoutSettingsTab();
}

std::string ReadControlText(HWND h) {
    const int len = ::GetWindowTextLengthW(h);
    std::wstring buf(static_cast<std::size_t>(len) + 1, L'\0');
    ::GetWindowTextW(h, buf.data(), len + 1);
    buf.resize(static_cast<std::size_t>(len));
    return Win32Platform::WideToUtf8(buf);
}

// Pull every control's text back into the model. Called on OK, so the dialog never
// validates stale values.
void CollectSettingsValues() {
    for (const auto& [id, control] : g_settings.fieldControls) {
        const SettingsField* field = g_settings.model.Find(id);
        if (!field) continue;
        if (field->kind == SettingsFieldKind::Bool) {
            const LRESULT state = ::SendMessageW(control, BM_GETCHECK, 0, 0);
            g_settings.model.SetValue(id, state == BST_CHECKED ? "true" : "false");
        } else if (field->kind == SettingsFieldKind::Choice) {
            const int sel = static_cast<int>(::SendMessageW(control, CB_GETCURSEL, 0, 0));
            if (sel >= 0 && sel < static_cast<int>(field->choices.size())) {
                g_settings.model.SetValue(id, field->choices[static_cast<std::size_t>(sel)]);
            }
        } else {
            g_settings.model.SetValue(id, ReadControlText(control));
        }
    }
}

void AddExclusionFromControls() {
    ExclusionRule rule{};
    rule.kind = static_cast<ExclusionKind>(std::max<LRESULT>(
        0, ::SendMessageW(g_settings.excKind, CB_GETCURSEL, 0, 0)));
    rule.pattern = ReadControlText(g_settings.excPattern);
    rule.minSizeBytes = std::strtoull(ReadControlText(g_settings.excMin).c_str(), nullptr, 10);
    rule.maxSizeBytes = std::strtoull(ReadControlText(g_settings.excMax).c_str(), nullptr, 10);
    if (g_settings.model.AddExclusion(rule)) {
        ::SetWindowTextW(g_settings.status, L"");
        ::SetWindowTextW(g_settings.excPattern, L"");
        RefreshExclusionList();
    } else {
        const auto& errors = g_settings.model.ExclusionErrors();
        const std::string key = errors.empty() ? std::string(settings_keys::kErrPatternInvalid) : errors[0];
        ::SetWindowTextW(g_settings.status, Win32Platform::Utf8ToWide(std::string(StringTable::Lookup(key))).c_str());
    }
}

std::filesystem::path SettingsConfigPath() {
    wchar_t exePath[MAX_PATH]{};
    ::GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    const std::filesystem::path exeDir = std::filesystem::path(exePath).parent_path();
    if (IsPortableMode(exeDir)) return exeDir / "auralite.json";
    wchar_t localAppData[MAX_PATH]{};
    const DWORD len = ::GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (len > 0) return std::filesystem::path(localAppData) / "AuraLite-Defrag" / "auralite.json";
    return exeDir / "auralite.json";
}

LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            g_settings.hwnd = hwnd;
            g_settings.tabs = ::CreateWindowExW(0, WC_TABCONTROLW, L"Settings",
                                                WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                                0, 0, 10, 10, hwnd, nullptr, nullptr, nullptr);
            for (int i = 0; i < static_cast<int>(kSettingsTabCount); ++i) {
                TCITEMW item{};
                item.mask = TCIF_TEXT;
                item.pszText = const_cast<LPWSTR>(SettingsTabTitle(i));
                TabCtrl_InsertItem(g_settings.tabs, i, &item);
            }
            TabCtrl_SetCurSel(g_settings.tabs, 0);
            g_settings.status = ::CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                                  0, 0, 10, 10, hwnd,
                                                  reinterpret_cast<HMENU>(IDC_SETTINGS_STATUS), nullptr, nullptr);
            g_settings.ok = ::CreateWindowExW(0, L"BUTTON", L"OK",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                              0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);
            g_settings.cancel = ::CreateWindowExW(0, L"BUTTON", L"Cancel",
                                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                                  0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
            BuildSettingsTab();
            return 0;
        }
        case WM_SIZE: {
            RECT rc{};
            ::GetClientRect(hwnd, &rc);
            const int margin = 12;
            const int buttonH = 26;
            const int buttonW = 100;
            ::MoveWindow(g_settings.tabs, margin, margin, rc.right - 2 * margin, rc.bottom - 3 * margin, TRUE);
            ::MoveWindow(g_settings.status, margin, rc.bottom - buttonH - margin - 22,
                         rc.right - 3 * margin - 2 * buttonW, 20, TRUE);
            ::MoveWindow(g_settings.ok, rc.right - margin - buttonW, rc.bottom - buttonH - margin,
                         buttonW, buttonH, TRUE);
            ::MoveWindow(g_settings.cancel, rc.right - margin - 2 * buttonW - 8,
                         rc.bottom - buttonH - margin, buttonW, buttonH, TRUE);
            LayoutSettingsTab();
            return 0;
        }
        case WM_NOTIFY: {
            const auto* hdr = reinterpret_cast<const NMHDR*>(lParam);
            if (hdr->hwndFrom == g_settings.tabs && hdr->code == TCN_SELCHANGE) {
                g_settings.activeTab = TabCtrl_GetCurSel(g_settings.tabs);
                BuildSettingsTab();
                ::InvalidateRect(hwnd, nullptr, TRUE);
            }
            return 0;
        }
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IDOK: {
                    CollectSettingsValues();
                    if (!g_settings.model.Validate()) {
                        // Show the first refusal by its string key and stop: nothing is
                        // written, so a half-valid dialog cannot corrupt the config.
                        const auto& errors = g_settings.model.Errors();
                        std::string key = settings_keys::kErrNumber;
                        for (const auto& f : g_settings.model.Fields()) {
                            if (!f.errorKey.empty()) {
                                key = f.errorKey;
                                break;
                            }
                        }
                        if (!errors.empty() && errors[0].rfind("exclusions", 0) == 0) {
                            key = settings_keys::kErrPatternInvalid;
                        }
                        ::SetWindowTextW(g_settings.status,
                                         Win32Platform::Utf8ToWide(std::string(StringTable::Lookup(key))).c_str());
                        ::MessageBeep(MB_ICONWARNING);
                        return 0;
                    }
                    bool ok = false;
                    const AppConfig cfg = g_settings.model.ToConfig(&ok);
                    if (!ok) return 0;
                    const auto path = SettingsConfigPath();
                    std::error_code ec;
                    std::filesystem::create_directories(path.parent_path(), ec);
                    const auto saveRes = SaveConfigFileAtomic(path, cfg);
                    ::PostMessageW(::GetParent(hwnd), WM_AURALITE_SETTINGS_APPLIED, 0, 0);
                    if (!saveRes) {
                        const std::wstring warn =
                            L"The settings were applied for this session, but the file could not be written:\n" +
                            path.wstring();
                        ::MessageBoxW(hwnd, warn.c_str(), L"AuraLite-Defrag", MB_OK | MB_ICONWARNING);
                    }
                    ::DestroyWindow(hwnd);
                    return 0;
                }
                case IDCANCEL:
                    ::DestroyWindow(hwnd);
                    return 0;
                case IDC_SETTINGS_EXC_ADD: AddExclusionFromControls(); return 0;
                case IDC_SETTINGS_EXC_REMOVE: {
                    const int sel = static_cast<int>(::SendMessageW(g_settings.excList, LB_GETCURSEL, 0, 0));
                    if (sel >= 0) {
                        g_settings.model.RemoveExclusion(static_cast<std::size_t>(sel));
                        RefreshExclusionList();
                    }
                    return 0;
                }
                case IDC_SETTINGS_EXC_TOGGLE: {
                    const int sel = static_cast<int>(::SendMessageW(g_settings.excList, LB_GETCURSEL, 0, 0));
                    if (sel >= 0) {
                        const auto& rules = g_settings.model.Exclusions();
                        const bool enabled = rules[static_cast<std::size_t>(sel)].enabled;
                        g_settings.model.SetExclusionEnabled(static_cast<std::size_t>(sel), !enabled);
                        RefreshExclusionList();
                    }
                    return 0;
                }
                default:
                    break;
            }
            return 0;
        case WM_CLOSE:
            ::DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            DestroyTabControls();
            g_settings.hwnd = nullptr;
            return 0;
        default:
            break;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void MainWindow::ShowSettingsDialog() {
    g_settings = SettingsDialogState{};
    g_settings.model = SettingsModel::FromConfig(config_);

    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SettingsWndProc;
        wc.hInstance = hInst_;
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"AuraLiteSettings";
        ::RegisterClassExW(&wc);
        classRegistered = true;
    }

    // The width comes from the model at 2x expansion, so a localised label widens the
    // dialog instead of being clipped (P6-T07 accept 3).
    const SettingsLayout layout = g_settings.model.Layout(2.0);
    const int width = std::max(kSettingsDialogMinWidthPx, layout.totalWidth + 40);
    const int height = 520;

    RECT parentRect{};
    ::GetWindowRect(hwnd_, &parentRect);
    ::CreateWindowExW(WS_EX_DLGMODALFRAME, L"AuraLiteSettings", L"Settings",
                      WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CAPTION | WS_SYSMENU,
                      parentRect.left + 80, parentRect.top + 80, width, height, hwnd_, nullptr, hInst_, nullptr);
    if (!g_settings.hwnd) return;

    ::EnableWindow(hwnd_, FALSE);
    MSG msg{};
    bool quit = false;
    while (g_settings.hwnd && ::IsWindow(g_settings.hwnd)) {
        const BOOL got = ::GetMessageW(&msg, nullptr, 0, 0);
        if (got == 0 || got == -1) {
            quit = (got == 0 && msg.message == WM_QUIT);
            break;
        }
        if (!::IsDialogMessageW(g_settings.hwnd, &msg)) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
    }
    ::EnableWindow(hwnd_, TRUE);
    ::SetActiveWindow(hwnd_);
    if (quit) ::PostQuitMessage(static_cast<int>(msg.wParam));
}


namespace {

// ---- P6-T08: operation history dialog -------------------------------------
//
// Search box, "errors and skips only" filter, the history table and a CSV export. The
// filtering, the retention rule and the export format all live in OperationHistory; this
// file only moves strings.
struct HistoryDialogState {
    HWND hwnd{nullptr};
    HWND search{nullptr};
    HWND errorsOnly{nullptr};
    HWND list{nullptr};
    HWND exportButton{nullptr};
    HWND clearButton{nullptr};
    HWND close{nullptr};
    HWND status{nullptr};
    OperationHistory* history{nullptr}; // non-const so the Clear button can purge it
    int retentionDays{30};
    int maxOperations{500};
    std::vector<std::size_t> visible; // indices into history->Records()
};

HistoryDialogState g_history;

void RefreshHistoryList() {
    if (!g_history.hwnd || g_history.history == nullptr) return;
    HistoryFilter filter{};
    filter.query = ReadControlText(g_history.search);
    filter.errorsAndSkips = ::SendMessageW(g_history.errorsOnly, BM_GETCHECK, 0, 0) == BST_CHECKED;
    g_history.visible = g_history.history->Filter(filter);

    ListView_DeleteAllItems(g_history.list);
    const auto& records = g_history.history->Records();
    for (std::size_t row = 0; row < g_history.visible.size(); ++row) {
        const OperationRecord& r = records[g_history.visible[row]];
        std::wstring date = Win32Platform::Utf8ToWide(FormatIsoUtc(r.startedAtEpochSeconds));
        std::wstring volume = Win32Platform::Utf8ToWide(r.volumeId);
        std::wstring mode = Win32Platform::Utf8ToWide(r.mode + (r.dryRun ? " (dry run)" : "") +
                                                      (r.demo ? " (simulation)" : ""));
        std::wstring frag = Win32Platform::Utf8ToWide(HistoryPercentText(r.fragBeforePct) + " -> " +
                                                      HistoryPercentText(r.fragAfterPct));
        std::wstring moves = std::to_wstring(r.moves);
        std::wstring skips = std::to_wstring(r.skips);
        std::wstring result;
        if (r.ok()) {
            result = L"OK";
        } else {
            result = Win32Platform::Utf8ToWide(std::string(r.errorCodeName()) + " - " +
                                               std::string(StringTable::Lookup(r.messageKey())));
        }
        std::wstring duration = Win32Platform::Utf8ToWide(HistoryDurationText(r.durationMs));

        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(row);
        item.pszText = date.data();
        ListView_InsertItem(g_history.list, &item);
        ListView_SetItemText(g_history.list, static_cast<int>(row), 1, volume.data());
        ListView_SetItemText(g_history.list, static_cast<int>(row), 2, mode.data());
        ListView_SetItemText(g_history.list, static_cast<int>(row), 3, frag.data());
        ListView_SetItemText(g_history.list, static_cast<int>(row), 4, moves.data());
        ListView_SetItemText(g_history.list, static_cast<int>(row), 5, skips.data());
        ListView_SetItemText(g_history.list, static_cast<int>(row), 6, result.data());
        ListView_SetItemText(g_history.list, static_cast<int>(row), 7, duration.data());
    }
    std::string statusText;
    if (g_history.history->Size() == 0) {
        statusText = StringTable::Format("IDS_HISTORY_EMPTY",
                                         {std::to_string(g_history.retentionDays),
                                          std::to_string(g_history.maxOperations)});
    } else {
        statusText = StringTable::Format("IDS_HISTORY_STATUS",
                                         {std::to_string(g_history.visible.size()),
                                          std::to_string(g_history.history->Size())});
    }
    const std::wstring status = Win32Platform::Utf8ToWide(statusText);
    ::SetWindowTextW(g_history.status, status.c_str());
}

std::filesystem::path HistoryFilePath() {
    wchar_t exePath[MAX_PATH]{};
    ::GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    const std::filesystem::path exeDir = std::filesystem::path(exePath).parent_path();
    if (IsPortableMode(exeDir)) return exeDir / "auralite-history.json";
    wchar_t localAppData[MAX_PATH]{};
    const DWORD len = ::GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (len > 0) return std::filesystem::path(localAppData) / "AuraLite-Defrag" / "auralite-history.json";
    return exeDir / "auralite-history.json";
}

// The window handle is not needed: every control it moves is a member of g_history.
void LayoutHistoryDialog(int width, int height) {
    const int margin = 10;
    const int rowH = 24;
    ::MoveWindow(g_history.search, margin, margin, std::max<int>(160, width / 3), rowH, TRUE);
    ::MoveWindow(g_history.errorsOnly, margin + std::max<int>(160, width / 3) + 12, margin + 2, 220, rowH, TRUE);
    const int statusW = 220;
    ::MoveWindow(g_history.status, width - margin - statusW, margin + 3, statusW, rowH, TRUE);
    const int listTop = margin * 2 + rowH;
    const int buttonH = 26;
    ::MoveWindow(g_history.list, margin, listTop, width - 2 * margin,
                 std::max(80, height - listTop - buttonH - 3 * margin), TRUE);
    const int buttonW = 110;
    const int buttonY = height - buttonH - margin;
    ::MoveWindow(g_history.exportButton, width - margin - 2 * buttonW - 8, buttonY, 2 * buttonW, buttonH, TRUE);
    ::MoveWindow(g_history.clearButton, width - margin - 3 * buttonW - 16, buttonY, buttonW, buttonH, TRUE);
    ::MoveWindow(g_history.close, width - margin - buttonW, buttonY, buttonW, buttonH, TRUE);
}

LRESULT CALLBACK HistoryWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            g_history.hwnd = hwnd;
            g_history.search = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                                 0, 0, 10, 10, hwnd,
                                                 reinterpret_cast<HMENU>(IDC_HISTORY_SEARCH), nullptr, nullptr);
            const std::wstring hint = Win32Platform::Utf8ToWide(std::string(StringTable::Lookup("IDS_HISTORY_SEARCH_HINT")));
            ::SendMessageW(g_history.search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(hint.c_str()));
            const std::wstring errorsLabel =
                Win32Platform::Utf8ToWide(std::string(StringTable::Lookup("IDS_HISTORY_ERRORS_ONLY")));
            g_history.errorsOnly = ::CreateWindowExW(0, L"BUTTON", errorsLabel.c_str(),
                                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                                     0, 0, 10, 10, hwnd, nullptr, nullptr, nullptr);
            g_history.status = ::CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_RIGHT,
                                                 0, 0, 10, 10, hwnd, nullptr, nullptr, nullptr);
            g_history.list = ::CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"History",
                                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL,
                                               0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(IDC_HISTORY_LIST),
                                               nullptr, nullptr);
            ListView_SetExtendedListViewStyle(g_history.list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.pszText = const_cast<LPWSTR>(L"Started (UTC)");
            col.cx = 140;
            ListView_InsertColumn(g_history.list, 0, &col);
            col.pszText = const_cast<LPWSTR>(L"Volume");
            col.cx = 60;
            ListView_InsertColumn(g_history.list, 1, &col);
            col.pszText = const_cast<LPWSTR>(L"Mode");
            col.cx = 140;
            ListView_InsertColumn(g_history.list, 2, &col);
            col.pszText = const_cast<LPWSTR>(L"Fragmented before -> after");
            col.cx = 200;
            ListView_InsertColumn(g_history.list, 3, &col);
            col.pszText = const_cast<LPWSTR>(L"Moves");
            col.cx = 70;
            ListView_InsertColumn(g_history.list, 4, &col);
            col.pszText = const_cast<LPWSTR>(L"Skips");
            col.cx = 60;
            ListView_InsertColumn(g_history.list, 5, &col);
            col.pszText = const_cast<LPWSTR>(L"Result");
            col.cx = 320;
            ListView_InsertColumn(g_history.list, 6, &col);
            col.pszText = const_cast<LPWSTR>(L"Duration");
            col.cx = 90;
            ListView_InsertColumn(g_history.list, 7, &col);
            const std::wstring exportLabel =
                Win32Platform::Utf8ToWide(std::string(StringTable::Lookup("IDS_HISTORY_EXPORT")));
            g_history.exportButton = ::CreateWindowExW(0, L"BUTTON", exportLabel.c_str(),
                                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                                       0, 0, 10, 10, hwnd,
                                                       reinterpret_cast<HMENU>(IDC_HISTORY_EXPORT), nullptr, nullptr);
            const std::wstring closeLabel =
                Win32Platform::Utf8ToWide(std::string(StringTable::Lookup("IDS_HISTORY_CLOSE")));
            const std::wstring clearLabel =
                Win32Platform::Utf8ToWide(std::string(StringTable::Lookup("IDS_HISTORY_CLEAR")));
            g_history.clearButton = ::CreateWindowExW(0, L"BUTTON", clearLabel.c_str(),
                                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                                      0, 0, 10, 10, hwnd,
                                                      reinterpret_cast<HMENU>(IDC_HISTORY_CLEAR), nullptr, nullptr);
            g_history.close = ::CreateWindowExW(0, L"BUTTON", closeLabel.c_str(),
                                                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                                0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
            RefreshHistoryList();
            return 0;
        }
        case WM_SIZE:
            LayoutHistoryDialog(LOWORD(lParam), HIWORD(lParam));
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IDC_HISTORY_SEARCH:
                    if (HIWORD(wParam) == EN_CHANGE) RefreshHistoryList();
                    return 0;
                case IDC_HISTORY_EXPORT: {
                    const auto target = std::filesystem::temp_directory_path() / "auralite-history.csv";
                    const auto written = CsvExporter::WriteFileAtomic(target, g_history.history->BuildCsv());
                    std::string messageText;
                    if (written) {
                        messageText = StringTable::Format("IDS_HISTORY_EXPORT_OK",
                                                          {std::to_string(g_history.history->Size()),
                                                           target.string()});
                    } else {
                        messageText = std::string(StringTable::Lookup("IDS_HISTORY_EXPORT_FAILED"));
                    }
                    std::wstring text = Win32Platform::Utf8ToWide(messageText);
                    ::MessageBoxW(hwnd, text.c_str(), L"AuraLite-Defrag", MB_OK | MB_ICONINFORMATION);
                    return 0;
                }
                case IDC_HISTORY_CLEAR: {
                    if (g_history.history == nullptr) return 0;
                    const std::string question = StringTable::Format(
                        "IDS_HISTORY_CLEAR_CONFIRM", {std::to_string(g_history.history->Size())});
                    const std::wstring questionWide = Win32Platform::Utf8ToWide(question);
                    if (::MessageBoxW(hwnd, questionWide.c_str(), L"AuraLite-Defrag",
                                      MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
                        return 0;
                    }
                    g_history.history->Clear();
                    // The file is rewritten immediately, so a crash cannot resurrect what the
                    // user just asked to delete.
                    (void)g_history.history->SaveToFile(HistoryFilePath());
                    RefreshHistoryList();
                    return 0;
                }
                case IDCANCEL:
                    ::DestroyWindow(hwnd);
                    return 0;
                default:
                    break;
            }
            return 0;
        case WM_NOTIFY: {
            const auto* hdr = reinterpret_cast<const NMHDR*>(lParam);
            if (hdr->hwndFrom == g_history.errorsOnly) return 0;
            return 0;
        }
        case WM_CLOSE:
            ::DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            g_history.hwnd = nullptr;
            return 0;
        default:
            break;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}


// ---- P6-T12: simulation scenario picker -------------------------------------
//
// A list box of the scenarios that ship with the build, plus the two things a picker needs to
// be honest: it says nothing will be touched, and it refuses to open if there is nothing to
// list. The dialog is a standard list box on purpose - UI Automation, the keyboard and the
// high-contrast palette all work on it without a line of extra code (P6-T11's rule).
struct ScenarioPickerState {
    HWND hwnd{nullptr};
    HWND list{nullptr};
    HWND prompt{nullptr};
    HWND ok{nullptr};
    HWND cancel{nullptr};
    const std::vector<DemoScenario>* catalogue{nullptr};
    int selected{-1};
    bool accepted{false};
};

ScenarioPickerState g_picker;

void LayoutScenarioPicker() {
    if (g_picker.hwnd == nullptr) return;
    RECT rc{};
    ::GetClientRect(g_picker.hwnd, &rc);
    const int pad = 12;
    const int buttonW = 90;
    const int buttonH = 26;
    const int buttonsTop = rc.bottom - pad - buttonH;
    const int contentWidth = std::max(1, static_cast<int>(rc.right) - 2 * pad);
    ::MoveWindow(g_picker.prompt, pad, pad, contentWidth, 20, TRUE);
    ::MoveWindow(g_picker.list, pad, pad + 26, contentWidth,
                 std::max(1, buttonsTop - pad - 12 - (pad + 26)), TRUE);
    ::MoveWindow(g_picker.ok, rc.right - pad - buttonW, buttonsTop, buttonW, buttonH, TRUE);
    ::MoveWindow(g_picker.cancel, rc.right - pad - 2 * buttonW - 8, buttonsTop, buttonW, buttonH, TRUE);
}

LRESULT CALLBACK ScenarioPickerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            g_picker.hwnd = hwnd;
            const std::wstring prompt = Win32Platform::Utf8ToWide(std::string(StringTable::Lookup("IDS_DEMO_PICKER_PROMPT")));
            // The same two labels the settings dialog uses. They are Windows' own words and
            // deliberately not in the string table: "OK" and "Cancel" are chrome, not product
            // text, and a translator should not be able to change what the OS calls them.
            const std::wstring okText = L"OK";
            const std::wstring cancelText = L"Cancel";
            g_picker.prompt = ::CreateWindowExW(0, L"STATIC", prompt.c_str(), WS_CHILD | WS_VISIBLE,
                                                0, 0, 10, 10, hwnd, nullptr, nullptr, nullptr);
            g_picker.list = ::CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
                                                  LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                                              0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(100), nullptr, nullptr);
            g_picker.ok = ::CreateWindowExW(0, L"BUTTON", okText.c_str(),
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                            0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);
            g_picker.cancel = ::CreateWindowExW(0, L"BUTTON", cancelText.c_str(),
                                                WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                                0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);

            if (g_picker.catalogue != nullptr) {
                for (const auto& scenario : *g_picker.catalogue) {
                    const std::wstring line = Win32Platform::Utf8ToWide(scenario.id + "  " + scenario.description);
                    ::SendMessageW(g_picker.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.c_str()));
                }
                if (g_picker.selected >= 0) {
                    ::SendMessageW(g_picker.list, LB_SETCURSEL, static_cast<WPARAM>(g_picker.selected), 0);
                } else if (!g_picker.catalogue->empty()) {
                    ::SendMessageW(g_picker.list, LB_SETCURSEL, 0, 0);
                }
            }
            LayoutScenarioPicker();
            ::SetFocus(g_picker.list);
            return 0;
        }
        case WM_SIZE:
            LayoutScenarioPicker();
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IDOK: {
                    const LRESULT sel = ::SendMessageW(g_picker.list, LB_GETCURSEL, 0, 0);
                    if (sel == LB_ERR) {
                        ::MessageBoxW(hwnd, L"Choose a scenario first.", L"AuraLite-Defrag", MB_OK | MB_ICONINFORMATION);
                        return 0;
                    }
                    g_picker.selected = static_cast<int>(sel);
                    g_picker.accepted = true;
                    ::DestroyWindow(hwnd);
                    return 0;
                }
                case IDCANCEL:
                    ::DestroyWindow(hwnd);
                    return 0;
                case 100: // the list box: a double click is a confirmation
                    if (HIWORD(wParam) == LBN_DBLCLK) {
                        ::SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
                    }
                    return 0;
                default:
                    break;
            }
            return 0;
        case WM_CLOSE:
            ::DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            g_picker.hwnd = nullptr;
            g_picker.list = nullptr;
            g_picker.prompt = nullptr;
            g_picker.ok = nullptr;
            g_picker.cancel = nullptr;
            return 0;
        default:
            break;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void MainWindow::ShowScenarioPicker() {
    // Reloaded on every open: the developer tree gains scenarios, and a picker that caches a
    // stale list is a picker that lies about what the build can do.
    std::vector<std::string> problems;
    demoCatalogue_ = LoadDemoCatalogue(&problems);
    if (demoCatalogue_.empty()) {
        ::MessageBoxW(hwnd_, Win32Platform::Utf8ToWide(
                                 std::string(StringTable::Lookup("IDS_DEMO_ERR_NO_SCENARIOS"))).c_str(),
                      L"AuraLite-Defrag", MB_OK | MB_ICONWARNING);
        return;
    }
    for (const auto& problem : problems) {
        // A scenario that will not parse is a defect in the scenario, not something to hide.
        ::MessageBoxW(hwnd_, Win32Platform::Utf8ToWide(problem).c_str(), L"AuraLite-Defrag",
                      MB_OK | MB_ICONWARNING);
    }

    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = ScenarioPickerWndProc;
        wc.hInstance = hInst_;
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"AuraLiteScenarioPicker";
        ::RegisterClassExW(&wc);
        classRegistered = true;
    }

    g_picker = ScenarioPickerState{};
    g_picker.catalogue = &demoCatalogue_;
    for (std::size_t i = 0; i < demoCatalogue_.size(); ++i) {
        if (demoCatalogue_[i].id == demoScenario_.id) g_picker.selected = static_cast<int>(i);
    }

    RECT parentRect{};
    ::GetWindowRect(hwnd_, &parentRect);
    const std::wstring title = Win32Platform::Utf8ToWide(std::string(StringTable::Lookup("IDS_DEMO_PICKER_TITLE")));
    ::CreateWindowExW(WS_EX_DLGMODALFRAME, L"AuraLiteScenarioPicker", title.c_str(),
                      WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CAPTION | WS_SYSMENU, parentRect.left + 120,
                      parentRect.top + 120, ScaleDip(520, DpiPercent()), ScaleDip(360, DpiPercent()), hwnd_, nullptr,
                      hInst_, nullptr);
    if (g_picker.hwnd == nullptr) return;

    ::EnableWindow(hwnd_, FALSE);
    MSG msg{};
    bool quit = false;
    while (g_picker.hwnd != nullptr && ::IsWindow(g_picker.hwnd)) {
        const BOOL got = ::GetMessageW(&msg, nullptr, 0, 0);
        if (got == 0 || got == -1) {
            quit = (got == 0 && msg.message == WM_QUIT);
            break;
        }
        if (!::IsDialogMessageW(g_picker.hwnd, &msg)) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
    }
    ::EnableWindow(hwnd_, TRUE);
    ::SetActiveWindow(hwnd_);
    g_picker.catalogue = nullptr;

    if (g_picker.accepted && g_picker.selected >= 0 &&
        static_cast<std::size_t>(g_picker.selected) < demoCatalogue_.size()) {
        StartDemoScenario(demoCatalogue_[static_cast<std::size_t>(g_picker.selected)]);
    }
    if (quit) ::PostQuitMessage(static_cast<int>(msg.wParam));
}

void MainWindow::StartDemoScenario(const DemoScenario& scenario) {
    demoScenario_ = scenario;
    demoMode_ = true;
    ::CheckMenuItem(hMenu_, IDM_TOOLS_DEMO_MODE, MF_BYCOMMAND | MF_CHECKED);
    RefreshVolumeList(true);
    UpdateActionStates();
    // The banner takes height off the content pane, so the minimum window grows with it; the
    // relayout also re-answers WM_GETMINMAXINFO through ShellMinimumSize.
    Relayout(currentDpi_);
    ::SendMessageW(hwndStatus_, SB_SETTEXTW, 0,
                   reinterpret_cast<LPARAM>(Win32Platform::Utf8ToWide(
                       std::string(StringTable::Lookup("IDS_DEMO_STATUS"))).c_str()));
    ::InvalidateRect(hwnd_, nullptr, TRUE);
}

namespace {

} // namespace

void MainWindow::ShowHistoryDialog() {
    g_history = HistoryDialogState{};
    {
        std::lock_guard lock(stateMutex_);
        g_history.history = &history_;
        g_history.retentionDays = static_cast<int>(config_.logRetentionDays);
        g_history.maxOperations = config_.maxHistoryOperations;
    }

    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = HistoryWndProc;
        wc.hInstance = hInst_;
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"AuraLiteHistory";
        ::RegisterClassExW(&wc);
        classRegistered = true;
    }

    RECT parentRect{};
    ::GetWindowRect(hwnd_, &parentRect);
    const std::wstring title = Win32Platform::Utf8ToWide(std::string(StringTable::Lookup("IDS_HISTORY_TITLE")));
    ::CreateWindowExW(WS_EX_DLGMODALFRAME, L"AuraLiteHistory", title.c_str(),
                      WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CAPTION | WS_SYSMENU, parentRect.left + 70,
                      parentRect.top + 70, kHistoryDialogMinWidthDip, 560, hwnd_, nullptr, hInst_, nullptr);
    if (!g_history.hwnd) return;
    RefreshHistoryList();

    ::EnableWindow(hwnd_, FALSE);
    MSG msg{};
    bool quit = false;
    while (g_history.hwnd && ::IsWindow(g_history.hwnd)) {
        const BOOL got = ::GetMessageW(&msg, nullptr, 0, 0);
        if (got == 0 || got == -1) {
            quit = (got == 0 && msg.message == WM_QUIT);
            break;
        }
        if (!::IsDialogMessageW(g_history.hwnd, &msg)) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
    }
    ::EnableWindow(hwnd_, TRUE);
    ::SetActiveWindow(hwnd_);
    g_history.history = nullptr;
    if (quit) ::PostQuitMessage(static_cast<int>(msg.wParam));
}

LRESULT MainWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED && config_.minimizeToTray) {
                // "Minimise to the notification area" means the taskbar button goes away too,
                // so the operation can finish without a window in the way.
                ::ShowWindow(hwnd_, SW_HIDE);
                if (!trayHintShown_) {
                    trayHintShown_ = true;
                    NotificationMessage hint{};
                    hint.titleKey = "IDS_APP_TITLE";
                    hint.body = std::string(StringTable::Lookup("IDS_TRAY_MINIMIZED_HINT"));
                    hint.severity = NotificationSeverity::Info;
                    ShowTrayBalloon(hint);
                }
                return 0;
            }
            Relayout(currentDpi_);
            return 0;

        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wParam);
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            ::SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                           suggested->right - suggested->left, suggested->bottom - suggested->top,
                           SWP_NOZORDER | SWP_NOACTIVATE);
            Relayout(newDpi);
            return 0;
        }

        case WM_GETMINMAXINFO: {
            // P6-T01: the floor is the model's answer at the current scale, in client
            // pixels, plus the non-client frame. The old 900x560 was a 100% number and let
            // a 200% window shrink into a clipped layout.
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            const SizePx minimum = ShellMinimumSize(DpiPercent(), ShellStrings());
            RECT frame{0, 0, minimum.width, minimum.height};
            ::AdjustWindowRectEx(&frame, static_cast<DWORD>(::GetWindowLongPtrW(hwnd_, GWL_STYLE)),
                                 ::GetMenu(hwnd_) != nullptr,
                                 static_cast<DWORD>(::GetWindowLongPtrW(hwnd_, GWL_EXSTYLE)));
            mmi->ptMinTrackSize.x = frame.right - frame.left;
            mmi->ptMinTrackSize.y = frame.bottom - frame.top;
            return 0;
        }

        case WM_NOTIFY: {
            const auto* hdr = reinterpret_cast<const NMHDR*>(lParam);
            if (hdr->idFrom == IDC_MAIN_TABS && hdr->code == TCN_SELCHANGE) {
                activeTab_ = TabCtrl_GetCurSel(hwndTabs_);
                Relayout(currentDpi_);
                ::InvalidateRect(hwnd_, nullptr, FALSE);
            } else if (hdr->idFrom == IDC_FILE_LIST) {
                if (hdr->code == NM_CUSTOMDRAW) {
                    // P6-T05: colour each row by its file-type class. The colours come
                    // from the theme palette's counterpart in type_colors.hpp, which is
                    // contrast-checked per theme in the portable suite.
                    auto* cd = reinterpret_cast<LPNMLVCUSTOMDRAW>(lParam);
                    switch (cd->nmcd.dwDrawStage) {
                        case CDDS_PREPAINT:
                            return CDRF_NOTIFYITEMDRAW;
                        case CDDS_ITEMPREPAINT:
                            return CDRF_NOTIFYSUBITEMDRAW;
                        case CDDS_ITEMPREPAINT | CDDS_SUBITEM: {
                            const auto row = static_cast<std::size_t>(cd->nmcd.dwItemSpec);
                            const FileEntry& file = fileModel_.Row(row);
                            cd->clrText = ToColorRef(TypeTextColor(file.category, palette_.mode));
                            if (file.state == FileState::Excluded) {
                                cd->clrText = ToColorRef(palette_.textSecondary);
                            } else if (cd->iSubItem == 1 && file.fragmentCount > 1) {
                                cd->clrText = ToColorRef(
                                    palette_.clusterColors[static_cast<std::size_t>(ClusterCategory::Fragmented)]);
                            }
                            return CDRF_NEWFONT;
                        }
                        default:
                            return CDRF_DODEFAULT;
                    }
                }
                if (hdr->code == NM_DBLCLK) {
                    const auto* activate = reinterpret_cast<const NMITEMACTIVATE*>(lParam);
                    ShowFileDetail(activate->iItem);
                } else if (hdr->code == LVN_GETDISPINFOW) {
                    OnFileListGetDispInfo(const_cast<NMLVDISPINFOW*>(reinterpret_cast<const NMLVDISPINFOW*>(lParam)));
                } else if (hdr->code == LVN_COLUMNCLICK) {
                    SortFileList(reinterpret_cast<const NMLISTVIEW*>(lParam)->iSubItem);
                } else if (hdr->code == LVN_KEYDOWN) {
                    // Ctrl+1..5 sorts from the keyboard, matching the View > Sort by menu.
                    const auto* key = reinterpret_cast<const NMLVKEYDOWN*>(lParam);
                    if (::GetKeyState(VK_CONTROL) < 0 && key->wVKey >= L'1' && key->wVKey <= L'5') {
                        SortFileList(static_cast<int>(key->wVKey - L'1'));
                    }
                }
            } else if (hdr->idFrom == IDC_DRIVE_LIST && hdr->code == LVN_ITEMCHANGED) {
                const int index = ListView_GetNextItem(hwndDriveList_, -1, LVNI_SELECTED);
                if (driveModel_.SelectIndex(index)) selectedDriveIndex_ = driveModel_.SelectedIndex();
                UpdateActionStates();
                ::InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }

        case WM_COMMAND:
            switch (LOWORD(wParam)) {
                case IDM_FILE_EXIT: ::DestroyWindow(hwnd_); break;
                case IDM_FILE_EXPORT_PNG: ExportPng(); break;
                case IDM_FILE_EXPORT_CSV: ExportCsv(); break;
                case IDM_ACTION_ANALYZE: StartOperation(DefragMode::Analyze, false); break;
                case IDM_ACTION_DEFRAG: StartOperation(DefragMode::FullDefrag, false); break;
                case IDM_ACTION_QUICK: StartOperation(DefragMode::QuickDefrag, false); break;
                case IDM_ACTION_FREE_SPACE: StartOperation(DefragMode::DefragFreeSpace, false); break;
                case IDM_ACTION_MOVE_LARGE: StartOperation(DefragMode::MoveLargeToEnd, false); break;
                case IDM_ACTION_DRY_RUN: StartOperation(DefragMode::FullDefrag, true); break;
                case IDM_ACTION_PAUSE: cancelToken_.RequestPause(); UpdateActionStates(); break;
                case IDM_ACTION_RESUME: cancelToken_.Resume(); UpdateActionStates(); break;
                case IDM_ACTION_STOP: cancelToken_.RequestCancel(); UpdateActionStates(); break;
                case IDM_VIEW_DRIVE_MAP: TabCtrl_SetCurSel(hwndTabs_, 0); activeTab_ = 0; Relayout(currentDpi_); break;
                case IDM_VIEW_FILE_LIST: TabCtrl_SetCurSel(hwndTabs_, 1); activeTab_ = 1; Relayout(currentDpi_); break;
                case IDM_VIEW_MAP_TABLE: ToggleMapTable(); break;
                case IDM_VIEW_REFRESH: RefreshVolumeList(); UpdateActionStates(); break;
                case IDM_VIEW_TOGGLE_THEME:
                    SwitchTheme(config_.theme == ThemeMode::Light ? ThemeMode::Dark : ThemeMode::Light);
                    break;
                case IDM_VIEW_ZOOM_1X: SetZoom(1); break;
                case IDM_VIEW_ZOOM_4X: SetZoom(4); break;
                case IDM_VIEW_ZOOM_16X: SetZoom(16); break;
                case IDM_VIEW_SORT_NAME: SortFileList(0); break;
                case IDM_VIEW_SORT_FRAGMENTS: SortFileList(1); break;
                case IDM_VIEW_SORT_SIZE: SortFileList(2); break;
                case IDM_VIEW_SORT_STATE: SortFileList(3); break;
                case IDM_VIEW_SORT_PATH: SortFileList(4); break;
                case IDM_VIEW_SORT_TYPE: {
                    // Type is not a column of its own; it sorts the visible rows by the
                    // category the highlighter uses, which is what the user sees.
                    fileModel_.Sort(FileSortColumn::Type, true);
                    sortColumn_ = FileSortColumn::Type;
                    sortAscending_ = true;
                    ListView_SetItemCountEx(hwndFileList_, static_cast<int>(fileModel_.RowCount()), LVSICF_NOSCROLL);
                    ::InvalidateRect(hwndFileList_, nullptr, TRUE);
                    break;
                }
                case IDM_VIEW_FILTER_FRAGMENTED: ToggleFragmentFilter(); break;
                case IDM_VIEW_FILE_DETAIL: {
                    const int row = ListView_GetNextItem(hwndFileList_, -1, LVNI_SELECTED);
                    ShowFileDetail(row);
                    break;
                }
                case IDM_TOOLS_SETTINGS: ShowSettingsDialog(); break;
                case IDM_TOOLS_HISTORY: ShowHistoryDialog(); break;
                case IDM_TOOLS_DEMO_MODE: ToggleDemoMode(); break;
                case IDM_TOOLS_DEMO_SCENARIO: ShowScenarioPicker(); break;
                case IDM_HELP_ABOUT: ShowAboutDialog(); break;
            }
            return 0;

        case WM_DEVICECHANGE:
            // Arrival and removal are reported by the system; the 2 s poll below is only
            // a backstop for the cases Windows does not raise a message for (P6-T02
            // accept 1: status within 2 s of a VHDX attach).
            if (wParam == DBT_DEVICEARRIVAL || wParam == DBT_DEVICEREMOVECOMPLETE ||
                wParam == DBT_DEVNODES_CHANGED) {
                RefreshVolumeList();
                UpdateActionStates();
            }
            return TRUE;

        case WM_TIMER:
        case WM_AURALITE_SNAPSHOT: {
            if (msg == WM_TIMER && ++volumePollTicks_ >= 20 && !worker_.joinable()) {
                volumePollTicks_ = 0;
                RefreshVolumeList();
                UpdateActionStates();
            }
            ProgressSnapshot snap{};
            {
                std::lock_guard lock(stateMutex_);
                snap = latestProgress_;
            }
            const std::wstring statusText = Win32Platform::Utf8ToWide(
                (demoMode_ ? std::string(StringTable::Lookup("IDS_DEMO_STATUS")) + " | " : std::string()) +
                std::string(StringTable::Lookup(snap.statusKey)) + " | " +
                FormatPercent(snap.percentComplete));
            ::SendMessageW(hwndStatus_, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(statusText.c_str()));
            if (activeTab_ == 0) ::InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }

        case WM_AURALITE_SETTINGS_APPLIED: {
            // The dialog wrote the file; pick the config up so the running window
            // matches what was saved (theme, map grid, tray and quiet hours).
            auto loaded = LoadConfigFile(SettingsConfigPath());
            if (loaded) {
                config_ = loaded.Value();
                notifications_.SetPolicy(NotificationPolicy::FromConfig(config_));
                UpdateTrayIcon();
                ApplyRuntimeTheme(config_.theme);
            }
            return 0;
        }

        case WM_MOUSEWHEEL:
            // P7-T02: Ctrl+wheel cycles 1x/4x/16x, which is where a user reaches for zoom.
            // Only over the map, so a wheel in the file list still scrolls it.
            if ((GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) != 0 && activeTab_ == 0) {
                POINT clientPoint{static_cast<LONG>(GET_X_LPARAM(lParam)), static_cast<LONG>(GET_Y_LPARAM(lParam))};
                ::ScreenToClient(hwnd_, &clientPoint);
                const RectPx& content = lastLayout_.content;
                if (clientPoint.x >= content.left && clientPoint.x < content.right &&
                    clientPoint.y >= content.top && clientPoint.y < content.bottom) {
                    SetZoom(NextZoom(zoomFactor_));
                    return 0;
                }
            }
            break;

        case WM_AURALITE_TRAY:
            HandleTrayMessage(lParam);
            return 0;

        case WM_KEYDOWN:
            if (wParam == 0x75) { // VK_F6: cycle focus between the three panes
                HWND order[3] = {hwndDriveList_, hwndTabs_, activeTab_ == 1 ? hwndFileList_ : hwndMapTable_};
                HWND focused = ::GetFocus();
                int next = 0;
                for (int i = 0; i < 3; ++i) {
                    if (order[i] == focused) next = (i + 1) % 3;
                }
                if (focused == nullptr || focused == hwnd_) next = 0;
                if (order[next] != nullptr && ::IsWindowVisible(order[next])) {
                    ::SetFocus(order[next]);
                } else {
                    ::SetFocus(hwnd_); // the map pane: focus stays on the window, which draws the ring
                }
                ::InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            break;

        case WM_THEMECHANGED:
            // The user switched a Windows theme: high contrast may have come or gone.
            RefreshFromSystemTheme();
            return 0;

        case WM_SETTINGCHANGE:
            if (wParam == SPI_SETHIGHCONTRAST || wParam == SPI_SETNONCLIENTMETRICS) {
                RefreshFromSystemTheme();
                return 0;
            }
            break;

        case WM_AURALITE_OP_DONE:
            driveModel_.ClearBusy();
            RefreshVolumeList(true);
            PopulateFileList();
            UpdateActionStates();
            ::InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;

        case WM_ERASEBKGND:
            // P7-T02 (R-075): returning 0 without drawing is the single biggest source of
            // flicker on resize - Windows fills the client area with the class brush, the map
            // is drawn on top a moment later, and the user sees the flash between the two.
            // The paint handler below covers the entire client area on every frame, so the
            // erase is pure waste.
            return 1;

        case WM_PAINT: {
            // P6-T01: the first paint is the acceptance milestone. Everything before it is
            // the startup the budget measures; everything after it runs on a worker.
            if (!startupFirstPaintLogged_) {
                startupFirstPaintLogged_ = true;
                startup_.Mark(StartupBudget::kStageFirstPaint, StartupElapsedMs());
                LogStartupSummary();
            }
            PAINTSTRUCT ps{};
            ::BeginPaint(hwnd_, &ps);
            // ps.hdc, not GetDC(): BeginPaint has already validated the update region, and a
            // nested DC during a paint is a classic source of "why is my drawing missing".
            HDC dc = ps.hdc;

            // With WM_ERASEBKGND suppressed, the shell paints its own background. Everything
            // the window draws later lands on a defined colour instead of on whatever was
            // there before.
            RECT clientRect{};
            ::GetClientRect(hwnd_, &clientRect);
            HBRUSH windowBrush = ::CreateSolidBrush(RGB(palette_.windowBg.r, palette_.windowBg.g, palette_.windowBg.b));
            ::FillRect(dc, &clientRect, windowBrush);
            ::DeleteObject(windowBrush);

            // P6-T12: the simulation banner is a band of the shell, not a decoration inside
            // the map. It is drawn first, it spans the window, and it is drawn in every state
            // and on both tabs - a user who scrolls to the file list must not lose the one
            // piece of information that says nothing real is happening.
            if (lastLayout_.bannerVisible && !lastLayout_.banner.Empty()) {
                RECT band = {lastLayout_.banner.left, lastLayout_.banner.top, lastLayout_.banner.right,
                             lastLayout_.banner.bottom};
                HBRUSH fill = ::CreateSolidBrush(RGB(palette_.warningBg.r, palette_.warningBg.g, palette_.warningBg.b));
                ::FillRect(dc, &band, fill);
                ::DeleteObject(fill);
                // A leading rule in the text colour: the band must read as a warning strip
                // even in a screenshot with the text too small to read.
                RECT rule = {band.left, band.top, band.left + ScaleDip(4, DpiPercent()), band.bottom};
                HBRUSH ruleBrush = ::CreateSolidBrush(RGB(palette_.warningText.r, palette_.warningText.g, palette_.warningText.b));
                ::FillRect(dc, &rule, ruleBrush);
                ::DeleteObject(ruleBrush);

                RECT text = band;
                text.left += ScaleDip(12, DpiPercent());
                text.right -= ScaleDip(8, DpiPercent());
                const std::wstring line = Win32Platform::Utf8ToWide(DemoBannerFor(demoScenario_).FullText());
                ::SetBkMode(dc, TRANSPARENT);
                ::SetTextColor(dc, RGB(palette_.warningText.r, palette_.warningText.g, palette_.warningText.b));
                ::DrawTextW(dc, line.c_str(), -1, &text,
                            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            }

            if (activeTab_ == 0) {
                // The SSD explanation belongs to the map pane; the demo banner does not, so
                // it is no longer passed to the renderer.
                std::wstring banner;
                if (!demoMode_) {
                    if (const DriveRow* selected = driveModel_.SelectedRow();
                        selected != nullptr && IsDefragBlockedMedia(selected->media)) {
                        banner = LoadResString(IDS_SSD_BLOCKED_BODY);
                    }
                }
                std::lock_guard lock(stateMutex_);
                renderer_.RenderClusterMap(hwnd_, latestGrid_, palette_, banner, zoomFactor_);
            }

            // P6-T11: the custom-drawn map has no control to draw a focus ring for it, so it
            // draws its own. Without this a keyboard user cannot tell where the focus is.
            if (activeTab_ == 0 && !mapTableVisible_ && ::GetFocus() == hwnd_) {
                RECT ring = {lastLayout_.content.left + 1, lastLayout_.content.top + 1,
                             lastLayout_.content.right - 1, lastLayout_.content.bottom - 1};
                ::DrawFocusRect(dc, &ring);
            }
            ::EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_CLOSE:
            // Closing while "minimise to the notification area" is on puts the window away
            // instead of ending the process: an operation in flight must not be killed by a
            // habit. Exit is explicit - the File menu, the tray menu, or Alt+F4 twice.
            if (config_.minimizeToTray && controller_.State() != OperationState::Idle) {
                ::ShowWindow(hwnd_, SW_HIDE);
                UpdateTrayIcon();
                return 0;
            }
            if (config_.minimizeToTray) {
                ::ShowWindow(hwnd_, SW_HIDE);
                UpdateTrayIcon();
                return 0;
            }
            ::DestroyWindow(hwnd_);
            return 0;

        case WM_DESTROY:
            if (hAccel_ != nullptr) {
                ::DestroyAcceleratorTable(hAccel_);
                hAccel_ = nullptr;
            }
            DestroyTrayIcon();
            ::KillTimer(hwnd_, kUiTimerId);
            ::PostQuitMessage(0);
            return 0;
    }
    return ::DefWindowProcW(hwnd_, msg, wParam, lParam);
}

#endif

} // namespace auralite
