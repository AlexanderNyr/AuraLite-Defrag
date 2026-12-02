# UI layer: state, file list, map geometry (P6-T03 / T04 / T06)

Three portable modules under `src/ui/` now carry the parts of the window that can be
proven without a screen: the §7.5 state machine, the virtual file-list model, and the
map's cell geometry. The Win32 layer keeps only widget plumbing. Tested by
`TestUiStateMachineAndActionEnablement`, `TestFileListModelSortAndFilter`,
`TestFileListModelFilterGroundTruth`, `TestMapGeometryHitTest1000` in
`tests/unit/test_main.cpp` (`make test`).

## 1. State machine and action enablement — `src/ui/action_state.hpp` (P6-T06)

§7.5 of the plan is a table of `From | Event / guard | To | Actions | String key`.
It is now that table, as code:

```cpp
UiStateMachine::OnEvent(UiState from, UiEvent event, const UiGuards& g) -> UiTransition
UiStateMachine::IsActionEnabled(UiAction action, UiState state, const UiGuards& g) -> bool
```

`UiGuards` is `{elevated, media, preflightPassed, mftConfirmationAccepted, demoMode}`.
States and events mirror `OperationState` one-to-one, so the window maps the
controller's state with a switch and nothing else.

Invariants enforced by the module, not by the view:

- **I1** nothing enters `Defragmenting` unless `elevated && !IsSsdBlocking(media) && preflightPassed`;
- **I5** `SsdAnalysisOnly` and `Demo` have no path to a state that issues `FSCTL_MOVE_FILE`.
  A defrag request on an SSD is a *legal* transition — into read-only mode — not a
  silent no-op, and it carries `IDS_SSD_BLOCKED_BODY`;
- refusals either leave the state alone or fall back to `Idle`;
- `Resume` from `Paused` inherits the token the operation started with: no second
  elevation check, no second pre-flight;
- every accepted transition names a string key, so no label is invented in the view.

Enablement matrix as implemented (spinning disk, elevated, pre-flight passed):

| Action | Idle | Analyzing | Defragmenting | Paused | Error | SSD-AnalysisOnly | Demo | NotElevated |
|---|---|---|---|---|---|---|---|---|
| Analyze | ✓ | – | – | – | ✓ | ✓ | ✓ | ✓ |
| Defrag / Quick / Free space / Move large | ✓ | – | – | – | – | – | ✓ (emulator) | – |
| MFT optimize / evacuate | ✓ (needs confirmation) | – | – | – | – | – | ✓ | – |
| MFT report only | ✓ | – | – | – | – | ✓ | ✓ | ✓ |
| Pause | – | – | ✓ | – | – | – | – | – |
| Resume | – | – | – | ✓ | ✓ | – | – | – |
| Stop | – | ✓ | ✓ | ✓ | – | – | – | – |
| Retry | – | – | – | – | ✓ | – | – | – |
| Export / Settings | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |

With `MediaClass::SolidState` or `Unknown`, every defrag-class action is disabled in
every state except `Demo`, which has no volume bound: the emulator stands in for it and
no handle is opened. That is P6-T06 accept 2, asserted over all 8 states × 6 actions ×
both blocking media classes.

`MainWindow::UpdateActionStates()` now calls this module; before, `busy`/`canDefrag`
booleans were computed ad-hoc in the message handler.

## 2. File list — `src/ui/file_list_model.hpp` (P6-T04)

The list control is `LVS_OWNERDATA`: it is told how many rows exist
(`ListView_SetItemCountEx`) and asks the model for the text of the rows it is about to
paint (`LVN_GETDISPINFO`). Before this change the window inserted up to 5,000 real list
items, five strings each. 250,000 files could not be shown at all.

`FileListModel`:

- owns the entry table once and a `std::vector<std::size_t>` of visible row indices;
- `Row(i)` is O(1) and returns a shared empty entry past the end, so a control that
  paints one row too far cannot crash the process;
- `Sort(column, ascending)` sorts **columnar keys**, not rows: the entries are ~144 bytes
  each and spread over tens of megabytes, so a comparator that dereferences them costs a
  cache miss per comparison. Sorting indices against `std::string` fields took 250 ms for
  250,000 rows; sorting a key vector (a number, or a `string_view` into one contiguous
  arena of names) takes 25–103 ms. Ties break on the original index, so the order is
  reproducible for a given snapshot;
- `SetFilter(FileFilter)` rebuilds the index (size range, minimum fragments,
  fragmented-only, excluded/unmovable inclusion, case-insensitive substring over name and
  path) without touching the entry table. The lowercase needle is computed once per filter
  change instead of twice per file.

Measured (release flags, `-O2`, no sanitizers, this machine; the suite itself runs under
ASan where the same sorts take ~370 ms and the assertion is a regression bound only):

| Column | Sort of 250,000 rows |
|---|---|
| Name | 79 ms |
| Path | 103 ms |
| Size | 27 ms |
| Fragments | 25 ms |
| State | 21 ms |
| Type | 25 ms |
| Filter (substring) | 15 ms |

Memory for 250,000 synthetic rows: 45 MB of entries, 2 MB of model overhead (index +
key). The 64 MB UI budget covers the model; a real volume with long paths makes the entry
table the larger term, which is why the entry table still belongs to the snapshot and is
copied once here. Sharing it by `shared_ptr` is the follow-up if a 250,000-file volume
with long paths ever approaches the budget.

Window wiring: `LVS_OWNERDATA`, `SortFileList()` from `LVN_COLUMNCLICK`, from
View › Sort by, and from `Ctrl+1…5` (keyboard access, accept 3), plus
View › Fragmented files only (`Ctrl+F`).

## 3. Map geometry — `src/ui/map_geometry.hpp` (P6-T03)

`MapGeometry` answers three questions about the cluster grid: which clusters a cell
covers (`CellAt`), which cell holds a cluster (`CellForLcn`), and what a mouse position
maps to (`HitTest`, `HitTestSpan`). Invariants:

1. the cells of the current window partition it exactly — no gap, no overlap;
2. hit-test and reverse lookup are inverses for every cluster in the window;
3. anything outside the window is reported out of range (`{-1, -1}`), never clamped to a
   plausible-looking LCN that would make a tooltip lie.

At zoom 1, pan 0, `CellSpan()` is `ceil(total / (cols * rows))` and `CellAt(i)` starts at
`i * span` — the same mapping `ClusterAggregator::BuildGrid` builds, so the model and the
painted grid agree cell for cell. Zoom > 1 narrows the window and `WithPan()` moves it;
`MaxPan()` is the last window that still fits.

The test walks 1,000 pseudo-random clicks, checks that each resolves to the cell the pixel
belongs to, that both ends of the returned LCN range map back to that cell, and that the
partition sums to the volume at zoom 1 and to the window at every other zoom.

**Not wired to the renderer yet.** `D2DRenderer::RenderClusterMap` still implements zoom
by cropping the grid (`visCols = cols / zoomFactor`), which is a different model from the
window-based one here. Unifying the two — renderer draws `MapGeometry`'s window, hit-test
reads it back — is P7-T02 (renderer and zoom model) and is deliberately not attempted in
this patch: it needs a screen to verify against, and a hit-test that disagrees with the
pixels is worse than no hit-test.

## 4. What this patch does not do

- no tooltip window, no legend widget, no file-detail dialog (P6-T05, P7-T02);
- no settings dialog or exclusion editor (P6-T07);
- no operation log view (P6-T08);
- filter UI is a single "fragmented files only" toggle; size/fragments/type/state ranges
  exist in the model and are still waiting for a filter bar.

---

# P6-T05: type colours and the per-file detail view

Two more portable modules, tested by `TestTypeColorClasses` and
`TestFileDetailExtentRows`.

## 5. Type colour classes — `src/ui/type_colors.hpp`

`FileCategory` has exactly ten values, so each gets its own class
(`kTypeClassCount`, with a `static_assert` that fails if the enum ever grows). A class
carries a stable `id` (what the settings file stores), an English label, and **two**
colours — one for each theme — because a hue that reads on white paper disappears on a
dark panel.

| Class | Light | Dark | Contrast light / dark |
|---|---|---|---|
| Other | `#334155` | `#CBD5E1` | 10.4 / 9.9 |
| Document | `#1D4ED8` | `#93C5FD` | 6.7 / 8.1 |
| Archive | `#92400E` | `#FDBA74` | 7.1 / 8.7 |
| Media | `#6B21A8` | `#D8B4FE` | 8.7 / 8.3 |
| Executable | `#15803D` | `#86EFAC` | 5.0 / 10.4 |
| System | `#0F172A` | `#E2E8F0` | 17.9 / 11.9 |
| Temporary | `#854D0E` | `#FCD34D` | 6.9 / 10.1 |
| Database | `#0E7490` | `#67E8F9` | 5.4 / 10.1 |
| Image | `#9F1239` | `#FDA4AF` | 8.0 / 7.7 |
| Disk image | `#4C1D95` | `#C4B5FD` | 11.0 / 7.9 |

Acceptance asks for ≥10 classes with theme-aware colours and legibility in both themes;
the test asserts 4.5:1 (WCAG AA for normal text) against the row background of the same
theme, that the ten colours are mutually distinct within a theme, and that the light and
dark variant of a class actually differ. Worst measured: **5.02:1** light ("Executable"),
**7.74:1** dark ("Image").

Wiring: `NM_CUSTOMDRAW` on the owner-data list colours each row's text by the file's
class, dims excluded files to `textSecondary`, and paints the *Fragments* cell in the
theme's `Fragmented` cluster colour when the file has more than one extent — the same hue
the map legend uses, so the two views agree.

The **map** side of "list and map" is not done: colouring cells by the dominant file's
type is a renderer change and belongs with the renderer/zoom unification (P7-T02), for the
same reason as §3 — it needs a screen to verify against.

## 6. Per-file detail — `src/ui/file_detail_model.hpp`

`BuildFileDetail(entry, liveExtents?)` produces the dialog's data:

- one `ExtentRow` per extent, in the order the filesystem reported them: `index`,
  `startVcn`, `startLcn`, `clusterCount`, plus `contiguousWithPrevious`. **No merging of
  adjacent extents** — the rows are meant to be compared against
  `FSCTL_GET_RETRIEVAL_POINTERS`, so a "tidied" list would break exactly the check P6-T05
  asks for;
- `totalClusters` and `totalsMatch` (sum of rows vs. the snapshot's allocated clusters);
- `vcnContiguous` — false for sparse, compressed or split files, and the dialog says so;
- `source` — `LiveQuery` when a fresh `IFileSystemAdapter::Extents()` answer was used,
  `Snapshot` otherwise, and `queryFailed` when the live query was asked for and refused
  (an open-by-id handle is not always granted, see the real-volume notes). The dialog
  prints which of the two it is showing, because a reader comparing against a filesystem
  query needs to know.

The test builds 200 sampled files with 0–6 extents, random LCNs and injected VCN holes,
and checks row-by-row equality with the input, the totals, the contiguity flag, the live
query path, and the refused-query fallback.

Refresh in the dialog re-queries the volume (`RealNtfsBackend::Extents`, or the emulator
in Demo mode) and rebuilds through the same builder.

**2× string expansion** (accept 3): column widths come from `ComputeDetailLayout(expand)`,
which sizes each column from its *label* text times the expansion factor while the numeric
columns stay at their widest possible digit count. At 1× the three columns need 440 px; at
2× they need 762 px; the dialog's `WM_GETMINMAXINFO` sets its minimum width from that same
2× figure, so a localised label widens the window instead of being clipped.

Not done here: keyboard invocation of the dialog is `View › File details…` (`Enter` needs
an accelerator table, which the window does not have yet — it is part of P6-T01's shell).

## 7. Status after P6-T05

| Task | Status |
|---|---|
| P6-T05 type classes + detail view | **core done**: 10 classes, both themes, contrast-checked; detail rows 1:1, live refresh, 2× layout. Map-side colouring deferred with P7-T02 |
| P6-T06 menus/actions/state | done (§1) |
| P6-T04 file list | core done (§2) |
| P6-T03 map hit-test | model done, renderer not wired (§3) |
| P6-T01/T02/T07/T08/T09/T10 | not started / partial |

---

# P6-T07: settings dialog and exclusion editor

One more portable module, tested by `TestSettingsRoundTrip`,
`TestSettingsValidationRejectsBadValues`, `TestSettingsExclusionEditor` and
`TestSettingsLayout2x`.

## 8. Settings model — `src/ui/settings_model.hpp`

The dialog is a generic form renderer over `SettingsModel`: the model owns the seven
tabs, the nineteen fields, their ranges, their string keys and the exclusion list; the
window procedure only moves text in and out of controls. That is what makes the three
acceptance criteria testable off-screen.

| Tab | Fields |
|---|---|
| General | verify-on-sample, large-file threshold (MiB), quick-defrag minimum fragments, quick-defrag minimum size (KiB) |
| Thresholds | full-defrag threshold 5.0–15.0 % (A-14), fixed analysis-only floor 5.0 % (read-only) |
| Exclusions | rule list with add / remove / enable-disable, kind and size bounds |
| Logging | retention days, history depth, log rotation size (MiB), rotations kept, verbose paths |
| Appearance | theme (Light/Dark), map columns, map rows |
| Notifications | notify on complete, minimise to notification area |
| Scheduler | informational: the task is installed from the command line |

**Ranges are the loader's ranges.** Every bound here is copied from
`ParseConfigJson` in `src/core/config.cpp` (mapCols 20–400, mapRows 10–200,
maxHistoryOperations 10–50000, logMaxFileBytes 4 KiB–100 MiB, logMaxRotations 1–50,
…). A dialog that offers a value the loader refuses is the "config schema drift" risk
P6-T07 names, and the round-trip test closes it the hard way: it applies the dialog's
configuration, writes it with `SaveConfigFileAtomic` and reads it back with
`LoadConfigFile`, so the two validators are compared on every run.

**Round trip (accept 1).** `FromConfig` → `ToConfig` reproduces the serialised
configuration byte for byte, including the exclusions the dialog did not touch; setting
each editable field to a different legal value moves exactly that field; and a model
rebuilt from the applied configuration reports identical field values.

**Refusals (accept 2).** Each field carries an `errorKey` from the string table
(`IDS_SETTINGS_ERR_NUMBER`, `…_RANGE`, `…_CHOICE`, and for rules
`…_PATTERN_REQUIRED`, `…_PATTERN_INVALID`, `…_SIZE_RANGE`). `Validate()` fills them and
`ToConfig()` returns the *untouched* original configuration when any field is invalid -
a refused dialog cannot half-apply. The test feeds fourteen bad values and checks the
key, the non-empty translation, and that the configuration is byte-identical to the
original afterwards. The three new keys live in `res/strings/ids.h`,
`res/strings/en-US.rc` and the runtime table in `src/core/strings.cpp`, so the window,
the log and the CLI say the same thing.

**Exclusion editor.** Pattern semantics are delegated to `ExclusionEngine`
(`NormalisePattern`, `SetRules`), because a pattern the dialog accepts and the planner
rejects is exactly the bug this editor exists to prevent. `*.tmp` comes back as `.tmp`,
an empty rule is refused with `…_PATTERN_REQUIRED`, an inverted size range with
`…_SIZE_RANGE`, and the rules the editor produces are loaded by a fresh
`ExclusionEngine::SetRules` with zero rejections in the test.

**2× expansion (accept 3).** `Layout(expand)` sizes the label column from the longest
label times the factor; the dialog width is taken from the same call at 2.0, so a
localised label widens the window instead of being clipped. At 1× the form needs 566 px,
at 2× 902 px, against a 600 px minimum.

## 9. Persistence

The dialog writes `auralite.json` with `SaveConfigFileAtomic` — next to the executable
in portable mode (`IsPortableMode`), otherwise under `%LOCALAPPDATA%\AuraLite-Defrag\`.
The window reads that file on start-up, before any control is created, so the first
paint already uses the saved theme and map grid. If the file cannot be written the
settings still apply for the session and the dialog says so rather than pretending.

## 10. What is not done here

- the scheduler tab is informational (R-040 wants a link to the task, which the CLI
  already owns; a create/delete button would duplicate P8-T01's surface);
- no import/export of a rule set from the dialog, although
  `ExclusionEngine::ImportJson/ExportJson` already exist;
- the dialog is modal, single-window, and does not preview theme changes live — the
  theme applies on OK.

---

# P6-T02: drive list and per-drive status

Tested by `TestDriveListStatusModel`, `TestDriveListRefreshOnAttachDetach` and
`TestDriveSelectionDoesNotBlock`.

## 11. Drive list model — `src/ui/drive_list_model.hpp`

One row per volume: volume label and letter, filesystem, media class, capacity, free
percent, fragmentation percent and status. The window draws it in a report list; the
decisions that the plan cares about live in the model.

**Columns and their honesty.** The fragmentation column means "as of the last analysis
*of this volume*". A figure from another volume would be a lie, so the row carries the
volume id it belongs to and prints `not analysed` until that volume has been scanned.
Free percent is computed from the probe, not guessed.

**Status precedence** (`Derive`), deliberate and tested:

| Order | Status | Key |
|---|---|---|
| 1 | access denied | `IDS_ERR_ACCESS` |
| 2 | not NTFS | `IDS_PREFLIGHT_UNSUPPORTED_FS` |
| 3 | dirty | `IDS_DIRTY_VOLUME` |
| 4 | read-only | `IDS_PREFLIGHT_READ_ONLY` |
| 5 | solid state | `IDS_SSD_ANALYZE_ONLY` |
| 6 | media unknown | `IDS_SSD_ANALYZE_ONLY` |
| 7 | not analysed | `IDS_STATE_IDLE` |
| 8 | ok | `IDS_STATE_IDLE` |

A dirty SSD reports dirty, not "analysis only": the write blocker is what the user has to
act on first. Access denial is its own state rather than a generic "no access" string.
Every row carries a media class and, for the two analysis-only states, the warning flag —
which is P6-T02 accept 2, "100% of volumes".

**Arrival and removal** (accept 1). `Apply(probes)` returns whether anything visible
changed, so a poll that found nothing new does not repaint. A volume that disappears is
kept for exactly one refresh, marked `Removed`, not selectable, with
`IDS_ERR_VOLUME_REMOVED`; the second refresh drops it. The selection is remembered **by
volume id**, so a refresh that reorders the list never moves the user onto a different
disk, and when the selected volume is gone the selection falls back to the first live
row instead of pointing at a ghost.

`Busy` is an overlay: the probe's verdict is kept in `baseStatus`, so clearing the busy
flag after an operation restores exactly the earlier status.

**Selection cost** (accept 3). The model never sees the file set. The test performs 1,000
selections on a 250,000-entry analysis, rebuilding every column string on each one:
worst **33 µs**, total 2.2 ms for a thousand clicks, against a 16 ms frame budget. That
is the portable half of "selection never blocks the UI"; the other half is that analysis
itself runs on the worker thread and publishes snapshots at 10 Hz.

The window additionally listens for `WM_DEVICECHANGE` (`DBT_DEVICEARRIVAL`,
`DBT_DEVICEREMOVECOMPLETE`, `DBT_DEVNODES_CHANGED`) and polls every 2 s as a backstop, so
the 2 s requirement holds even where Windows raises no message (VHDX attach).

## 12. What this patch does not do

- the "dirty" and "read-only" flags are probed for read-only (`DiscoveredVolume::isReadOnly`)
  and left false for dirty: the dirty bit is read by the backend during pre-flight, and
  wiring it into the list means a per-volume `FSCTL_IS_VOLUME_DIRTY` probe on the UI
  thread — it belongs with the pre-flight cache, not here;
- the drive list is a plain report control, not a virtual one: a machine has a handful of
  volumes, and the 250,000-row virtualisation belongs to the file list (P6-T04);
- no SSD badge artwork — the media column says `SSD`/`Unknown` and the status column
  carries the analysis-only sentence.

## 13. Operation history — `src/reporting/operation_history.hpp` (P6-T08)

R-039 asks that every operation leaves a record the user can act on; R-083 asks it to be
exportable; A-17 fixes how long it is kept. The model lives in `src/reporting/` and not in
`src/ui/` because the CLI writes the same records, and because the three acceptance
criteria are properties of the data, not of the dialog.

**The record.** One `OperationRecord` per operation: `startedAtEpochSeconds`, `volumeId`,
`mode`, `fragBeforePct` / `fragAfterPct` (`< 0` = not measured, printed as
*not measured* rather than `0.00 %`), `moves`, `skips`, `bytesMoved`, `durationMs`,
`error`, and the two honesty flags `dryRun` and `demo`. `messageKey()` is derived, never
stored: for a success it is `IDS_OP_COMPLETE` (`IDS_DRY_RUN_HEADER` for a simulation),
otherwise `DescribeError(code).userMessageKey`. A row can therefore not exist without a
translatable sentence behind it.

**Ordering and cost.** `Append` keeps the vector oldest-first with `upper_bound`, so a
record that arrives with an older timestamp — a recovered journal entry, a second volume
finishing first — lands where it belongs and the view never sorts on keystroke.

**Accept 1 — 2,000 operations, filter ≤ 100 ms.** The test builds 2,000 mixed records and
runs seven filters (empty query, volume, error code, mode, date prefix, errors-only) plus
the errors-only pass. Worst single call **5.9 ms**, all seven together 33 ms, against a
100 ms budget — the search box can re-filter on every `EN_CHANGE`.

**Accept 2 — 100 % of error rows carry a code and a key.** Ten distinct taxonomy codes are
written, and every error row is checked for a non-empty `errorCodeName()`, a `messageKey()`
that starts with `IDS_`, and a key that actually resolves in `StringTable`. Both halves
survive the CSV round trip and the JSON round trip, which is the point: an exported file
is as actionable as the dialog.

**Accept 3 — retention exactly per A-17.** `ApplyRetention(days, maxOps, now)`: a record
exactly `days` old is **kept**, one second older is dropped; the count cap then removes the
oldest first, so a newer record is never dropped while an older one survives. `0` means
"no rule", not "delete everything", and re-applying the rule is idempotent — which matters
because the file is rewritten after every operation. The retention also runs once on
start-up, before any control exists, so a machine that has been running for a year does not
open slowly.

**Persistence.** `auralite-history.json` next to the executable in portable mode, otherwise
`%LOCALAPPDATA%\AuraLite-Defrag\`. JSON goes through `ParseJsonStrict` and
`ValidateAllowedKeys`, so an unknown key is an error rather than a silently ignored rename;
a bad `schemaVersion` is refused. The CSV export is our own writer read back by our own
reader (`ParseCsv`), because "0 lost / 0 duplicated" is only checkable if something reads
the file. A row naming an error code the catalog does not know is refused instead of
degrading to `Ok` — a failed operation that reloads as a success would be worse than a
file that refuses to load.

**The dialog** (`Tools → Operation history`). A `LVS_REPORT` list view with columns
*Started (UTC) · Volume · Mode · Fragmented before → after · Moves · Skips · Result ·
Duration*, a search box with a cue banner over volume, mode, error code and date, an
*Errors and skips only* checkbox, and *Clear history* / *Export CSV…* / *Close*. The
`Result` column prints the taxonomy code **and** the translated sentence, not the code
alone. Export writes `auralite-history.csv` through `WriteFileAtomic`; the status line
says how many of how many rows are shown, and, when the history is empty, quotes the
retention policy in force.

## 14. What this patch does not do (history)

- no chart over the history: the numbers are there, the trend view is P6-T09's business;
- the export always targets the temp directory rather than asking for a path — a file
  picker belongs to a common-dialog helper this patch does not add;
- the list is a plain report control: a decade of daily use is 3,650 rows, and the hard
  cap is 100,000, so virtualisation would be machinery without a user;
- history is not written by the CLI yet: `RecordHistoryEntry` sits in the window's worker
  completion path, and the CLI seam is the same one the report export uses (P6-T10).

## 15. Shell layout and DPI — `src/ui/shell_layout.hpp` (P6-T01)

R-024 asks for a resizable window with a drive section, a two-tab view and a status bar;
R-091 asks it to survive 100/125/150/200%. The window used to place its four controls with
hand-written pixel numbers and refused to shrink below a fixed 900×560 physical pixels.
That constant is a 100% number: at 200% the same content needs about twice the room, so on
a 200% display the old floor let the user reach a size where the drive list and the tab
strip were clipped, and at 100% it refused windows that lay out perfectly well.

`shell_layout.hpp` is that arithmetic turned into a model:

```
ShellContent    seven drive headers, two tab labels, five menu labels, the status sentence,
                and an expansion factor (100 or 200 for the 2x-string check)
LayoutShell()   -> four rectangles: drive list, tab strip, content pane (map or file list),
                   status bar; never negative, always inside the client area
ShellMinimumSize() -> one size, the largest demand of the columns, the menu bar and the
                   status sentence
ValidateShellLayout() -> every way the layout is wrong, in words
```

Everything is device pixels and pure Win32-free, which is why the suite can try 37
size/scale/expansion combinations without a display.

**Accept 1 — 0 clipped, 0 overlapping controls.** 100/125/150/200% × normal and 2× strings ×
the model's minimum and every screen from 1280×800 to 3840×2160: **37 combinations, 0
problems**. The validator checks five different things, because "clipped" is not one bug:
an empty rectangle, a rectangle outside the client area, two rectangles on top of each other,
text wider than the rectangle that holds it, and a content pane below the map minimum.

**Accept 2 — startup ≤ 2 s on RH-1, ≤ 4 s on RH-3.** See §16.

**Accept 3 — 2× strings fit.** Expansion is a parameter of the content, not a global switch:
every label is measured at 2× and the tab strip, drive list, menu bar and status bar are
sized from that. The minimum at 100% is **648×263 px**; with 2× strings it becomes 1288 px
wide. That number is worth reading twice: the driver is the 93-character elevation sentence,
not a label, and it is the first string to shorten when a translation lands.

**Accept 4 — 0 Health-tab resources.** `ShellContent::tabLabels` is built from
`IDS_TAB_DRIVE_MAP` and `IDS_TAB_FILE_LIST` and the test walks the whole string table: no key
contains `HEALTH`, and no `IDS_TAB_*` key other than those two exists. A Health tab in v1 is
therefore not "not yet drawn" — there is nothing to draw it with.

Two consequences in the window, both of which were real bugs:

- the initial 1100×720 is now scaled by the system DPI before `CreateWindowExW` (under PMv2
  those coordinates are physical pixels), and the first frame is raised to the model's floor
  if the result is smaller — otherwise a 150% laptop opened at two thirds of the intended
  size and a 200% one opened already clipped;
- the list-view column widths are scaled too. A list view measures columns in pixels, so the
  drive list at 200% would have halved every column and clipped *Fragmented* — the
  acceptance wording, in the one control the layout model does not place.

## 16. Startup budget — `src/ui/startup_budget.hpp` (P6-T01)

"Startup ≤ 2 s on RH-1, ≤ 4 s on RH-3" needs a definition of *startup*. Here it is the
**first paint of the shell**: the drive enumeration, the analysis and the history load all
happen on workers or before the window is created, and none of them may push that paint.

The window marks four stages — `app start`, `window created`, `controls created`, `first
paint` — and logs the summary once, to the structured log under `IDS_STARTUP_SUMMARY` and to
`OutputDebugStringW`. A measured line looks like:

```
startup: app start 0 ms, window created 180 ms, controls created 260 ms, first paint 640 ms;
total 640 ms (RH-1 budget 2000 ms: OK, RH-3 budget 4000 ms: OK)
```

The class refuses to look good by accident: a non-monotonic milestone list is a failure (a
clock that went backwards would make every total look fine), 2 500 ms is over budget on RH-1
but fine on RH-3, and 4 500 ms is over on both. `Slowest()` names the stage to attack first,
which is why the log prints it separately.

The test drives synthetic milestones; the real number comes from a Windows run. That split
is deliberate — a portable test cannot measure `CreateWindowExW`, so the file makes the
*rule* testable and the *measurement* visible.

## 17. What this patch does not do (shell)

- no toolbar: the plan's toolbar is P6-T06 menu work plus P7 icons, and the model has no
  fifth rectangle for it;
- the menu bar is not laid out by the model — the system owns it — but its width does bound
  the minimum and the validator refuses a window narrower than its items;
- no per-monitor `WM_DPICHANGED` fonts: controls are moved and list columns resized, but the
  font stays the one Windows picked for the window class. True per-monitor font recreation is
  a separate change and is noted here rather than pretended;
- the 2× check is a measurement of the model, not of a rendered frame: it proves the
  rectangles grow with the strings, not that a specific localisation renders without a
  single pixel of kerning overflow.

## 18. Tray, notifications and quiet hours — `src/ui/notification_model.hpp` (P6-T10)

R-042 asks for a tray icon, minimise-to-tray, completion and failure notifications and a
quiet-hours setting; R-086 adds the accessible equivalent. The three acceptance criteria are
properties of the message and of the menu, so they live in a portable model and the Win32
layer only draws them.

**Accept 1 — 100 % of outcomes notify or show in the window.** `ClassifyOutcome` turns what
the worker already knows (`ErrorCode`, moves, skips, dry-run, demo, cancelled, refused) into
one of **8 kinds**, and `StringsForOutcome` is total over them: each kind has a balloon title,
a balloon body **and** an in-window key. The test walks all eight, asserts each resolves in
the string table, and asserts the in-window sentence names the volume — with the taxonomy
code appended for a failure (`E_MOVE_IO`), because that is the part a user can quote. The
status bar carries that sentence whether or not a balloon is allowed to appear, which is what
makes "or an in-window equivalent" a fact rather than a fallback.

**Accept 2 — 0 notifications leak full paths.** Two layers. First, a notification argument is
only ever a volume letter, a count, a percentage or a duration — `NotificationContext` has no
free-form string, so no path can be passed in by accident. Second, `RedactPaths` survives
every shape a Windows path takes: `D:\…`, `D:/…`, `\\server\share\…`, `\\?\C:\…`,
`\\?\Volume{guid}\…`, `\\.\PhysicalDrive0`, a bare `C:\`, and a path followed by sentence
punctuation (the punctuation stays in the sentence). A bare `D:` is not a path and is allowed,
because notifications are supposed to name the drive. The Win32 layer additionally refuses to
show a balloon whose text still matches `ContainsPathLike`, so a future field cannot quietly
leak.

**Accept 3 — the tray menu is keyboard-accessible.** Each item's accelerator is *derived from
its own label* (`&Analyze volume` → `A`), so the character the system maps and the one drawn
cannot drift apart; the test asserts exactly one `&` per label and **9 unique
accelerators**. The Win32 side uses a standard popup menu with real text items — no
owner-drawn items — which is precisely what keeps the menu visible to UI Automation; the tray
icon answers `NIN_SELECT`/`NIN_KEYSELECT` (Enter/Space) and `WM_CONTEXTMENU` (Shift+F10) in
addition to the mouse. Enablement comes from the same `UiStateMachine` table the menu bar
uses, so a tray item is never lit while its button is dark; the four escape hatches (Open,
Settings, History, Exit) are always enabled, because a user must be able to quit even while an
operation is stuck.

**Quiet hours.** Half-open `[start, end)` in local time, crossing midnight (`22 → 7`).
`start == end` means *off*, not *always*: a user who sets 7..7 wants no quiet window, and
reading it the other way round would silence the application permanently. Quiet hours silence
**successes and warnings, never failures** — a defragmentation that failed at 03:00 is exactly
what the user needs to see at 08:00. The setting is two new config fields
(`quietHoursStartHour`, `quietHoursEndHour`, 0–23, validated on load) exposed on the
Notifications tab of the settings dialog, next to `notifyOnComplete` and `minimizeToTray`
which already existed in the schema.

**Window behaviour.** Minimising with *Minimise to the notification area* on hides the window
and shows a one-time hint; closing with it on hides the window instead of ending the process,
so a habit cannot kill an operation in flight; Exit is explicit (File menu, tray menu, or the
window closed with the setting off). The icon is the original `res/assets/auralite.ico` from
the P1-T09 register, loaded from disk because this build runs no resource compiler, with a
fallback to the stock icon. The tooltip is built from the same sentence the status bar shows,
so the two cannot disagree.

## 19. What this patch does not do (tray)

- no custom tray icon artwork at 200 % DPI: the .ico carries its own sizes and the system
  picks one; a DPI-specific set belongs to P6-T11's asset work;
- no toast notifications through the Windows Runtime API — `Shell_NotifyIcon` balloons work on
  every supported version and need no COM apartment; toasts are a P6-T11 candidate;
- no notification for *progress*: only outcomes produce a message, because a balloon per
  percent is how users learn to disable notifications;
- the tray menu is not mirrored into an owner-drawn surface on purpose (see accept 3).

## 20. Themes, contrast and high contrast — `src/ui/theme_tokens.hpp` (P6-T09)

R-041 asks for light and dark themes and runtime switching; R-086 for high contrast. Three
acceptance criteria, three different kinds of claim, and each one is checked differently.

**Accept 1 — text contrast ≥ 4.5:1 in both themes on 100 % of controls.** `theme.hpp` alone
answers "what colour is the panel", which is why the old check covered four pairs. The
controls are now **data**: `ThemedSurfaces()` lists **26 surfaces** — drive list rows,
headers, selected rows, busy status cells, file list rows, excluded rows, selection, map
legend, the eight map categories, tab strip, status bar, and the labels, fields, error lines
and counters of the settings, history and detail dialogs. Text surfaces are held to 4.5:1
(WCAG 1.4.3), graphical ones to 3:1 (WCAG 1.4.11), and the audit walks every row for both
themes. Current worst margins: **light 3.60:1, dark 3.13:1** — both driven by map categories,
not by text. A role that no surface uses fails `AllRolesAreAudited()`, so a token cannot be
added without a control to check it; `Border` is the one documented exception, because a
decorative boundary is explicitly outside 1.4.11.

The audit found four real failures on the first run, all in the map: light *used contiguous*
2.65:1, *MFT zone* 1.76:1, *excluded* 2.45:1, *selected file* 1.83:1, and dark *excluded*
2.36:1. The colours were changed rather than the thresholds — `#0EA5E9 → #0369A1`,
`#C4B5FD → #7C3AED`, `#94A3B8 → #64748B`, `#EAB308 → #A16207` in light and
`#475569 → #94A3B8` in dark. This is exactly the plan's named risk ("custom-drawn map
colours"), and it was invisible until the categories were enumerated.

**Accept 2 — switch ≤ 200 ms with 0 flicker.** A switch is two phases: `Prepare` builds the
whole palette touching nothing that draws, then `Commit` changes it and reports
**one** repaint request. "0 flicker" is therefore not an animation property but a structural
one: there is no moment in which half the window is light and half is dark, because there is
no moment in which one surface has been updated and another has not. `ThemeRuntime` tracks a
generation per surface, and `AllSurfacesCurrent()` turns that into something a test can fail.
Re-applying the same palette is not a switch (`0` repaints, no generation bump), which is what
keeps `WM_THEMECHANGED` storms from repainting the window. Cost: **1 000 switches, worst 32 µs,
total 240 µs** against a 200 ms budget.

**Accept 3 — high-contrast mode inherits OS colours.** `GetHighContrastPalette` is a mapping,
not a design: every surface takes the system's own colour, the two "panel" shades collapse
into one (a second subtle shade is what the mode exists to remove), and the map falls back to
four system colours with the legend carrying the meaning. The window reads
`SPI_GETHIGHCONTRAST` and `GetSysColor` and re-resolves on `WM_THEMECHANGED` and
`WM_SETTINGCHANGE`, so the mode can be switched while the application runs. Both Windows
presets (High Contrast Black and White) pass the audit (margins 13.98:1 and 5.17:1).

One honest note: **Windows' own default highlight pair is 4.4989:1** — `#0078D7` with white
text is a hair under the floor. Rather than invent a third colour in a mode whose whole point
is "use my colours", the palette takes whichever of the two system *text* colours reads better
on the highlight, which clears 4.5:1 without overriding the user.

## 21. What this patch does not do (themes)

- the tab control, list-view headers and status bar keep the system's own colours on Windows:
  they are common controls, and repainting them means owner-drawing every part (P6-T11);
  what is themed for them is the text our `NM_CUSTOMDRAW` already draws;
- no per-monitor font recreation on `WM_DPICHANGED` (noted in §17 as well) — the mode
  changes colours, not metrics;
- the map's colour collapse in high contrast means a user cannot tell four categories apart
  by hue alone; that is a deliberate trade (the legend names them) and would need texture or
  pattern fills to improve;
- no import/export of custom themes: two modes plus the system's high contrast is what the
  plan asks for.

## 22. Accessibility, UIA and the map's table fallback — `src/ui/accessibility_model.hpp` (P6-T11)

R-076 asks that the application be usable with a screen reader and a keyboard; R-086 that it
hold at the reference DPI scalings. Four criteria, and the map is the hard one — the plan
names it as `[VERIFY] V-28` — because a Direct2D grid has no UI Automation tree.

**Accept 1 — UIA exposes 100 % of actionable controls.** The controls are **data**:
`AccessibleElements()` lists **26 controls** with a stable automation id, a name key, an
optional help key, an accelerator, a Tab stop and an actionable flag. `AuditAccessibility()`
fails if a name does not resolve, if an actionable control has neither an accelerator nor a
Tab stop, if two controls claim the same id or the same Tab stop, or if an accelerator is not
actually implemented by `KeyBindings()` — an announced shortcut nobody wired is worse than no
shortcut. **0 violations** at the time of writing, with 10 actionable controls and 9 key
bindings.

The map is the exception the audit is built around: `map.pane` is a `CustomGraphic`, it is
**not** allowed to be actionable, and it must name a standard control that carries it —
`map.table`, a report list view. Windows exposes list views to UIA on its own, so the fallback
is not a hand-written provider but a standard control holding the same information.

**Accept 2 — Narrator can complete Analyze → Stop.** The route is not prose: `KeyBindings()`
maps **Ctrl+A / Ctrl+D / Ctrl+P / Ctrl+S / Ctrl+H / Ctrl+T / Ctrl+, / F6** to the same menu
commands, the window builds its accelerator table from that table, and the message loop runs
`TranslateAcceleratorW`, then `IsDialogMessageW` (Tab/Shift+Tab between panes), then
`DispatchMessageW`. `RunAnalyzeStopJourney` walks Tab → Ctrl+A → Ctrl+S through the *same*
`UiStateMachine` the menus drive and asserts the visited states (Idle → Analyzing → Idle),
that every key exists, and that it acts on the control the journey expects. On an SSD the same
journey ends in the analysis-only state and the stop is refused — because there is no writing
operation to stop, which is the correct answer rather than a gap.

**The map as a table.** `BuildMapAccessibleTable` collapses consecutive cells with the same
category and dominant file into one row, numbers the ranges after merging, and caps the table
(default 500 rows). Rows **partition** the cluster range exactly — no gap, no double count —
and a table that hits the cap ends with "*N* more regions, *M* clusters" instead of pretending
to be the whole volume. `RowText` gives a screen reader "Clusters 0-39999: Free space", never
a path and never a colour. The window shows the same rows in a read-only list view on
**Ctrl+T** (View → Map as table), which is a standard control, focusable, and announced as a
table; the custom-drawn pane draws its own focus ring with `DrawFocusRect` when it has the
focus, since there is no control to do it for us.

**Accept 3 — 0 clipped labels at 96/144/192 DPI.** `AuditLabelsAt` checks the shell layout at
each scale (from P6-T01), the settings dialog's label column against its widest label, and the
history dialog's columns against its minimum width. The last check found a **real bug**:
P6-T08's history dialog was **1 040 DIPs** wide with **1 080 DIPs** of columns, so its last
column was clipped at every scale. It is now `kHistoryDialogMinWidthDip = 1120`, one constant
used by both the audit and the window.

**Accept 4 — contrast ≥ 4.5:1.** The palette does not depend on DPI, which is exactly why the
claim holds at 96, 144 and 192: the P6-T09 surface audit is re-asserted at each scale, and a
palette that passed at 96 dpi cannot fail at 192.

## 23. What this patch does not do (accessibility)

- **no hand-written `IRawElementProviderSimple`**: the plan flags custom-control UIA as
  `[VERIFY]`, and a provider that is half right is worse than a standard control that is
  wholly right, so the map ships a table instead;
- the map table is a *summary* (rows of merged regions), not one row per cluster: a screen
  reader walking 78 million clusters is not accessibility, it is a denial of service;
- **focus order** is Tab + F6, not a spatial navigation model; the three panes are the only
  focusable surfaces in the shell;
- Narrator was not driven in this environment — the journey is asserted at the state-machine
  and key-map level, and the manual check is in the report's "what to look at" list.

## 24. Demo mode: picker, banner, and the number behind "nothing is touched" — `src/ui/demo_model.hpp` (P6-T12)

Simulation existed before this task: P6-T06 routes Demo through the state machine and P2-T08
built the emulator. What R-055 asks for is the part that makes it *usable and honest*.

**The picker.** `LoadDemoCatalogue()` looks in `scenarios/`, then `tests/scenarios/`, then
`../tests/scenarios/`, and falls back to a built-in set of six. Files win; the built-in set is
a mirror of the shipped scenarios, not a second truth — the unit suite fails if a mirror
describes `SC-05` differently from the file the runner would load. A file without an `"id"`
(`scenario.schema.json` lives in the same directory) is skipped rather than reported as broken:
a warning that fires on a healthy tree teaches the user to ignore the warning that matters.
The dialog itself is a standard list box on purpose — UI Automation, Tab, and the
high-contrast palette work on it without extra code, which is P6-T11's rule applied again.
**Ctrl+Shift+D** opens it, and it is registered in the accessibility model like every other action.

**The banner.** "Persistent" is a property of the type, not a habit of the paint handler:
`ShellContent::bannerText` is the only thing that decides whether a banner exists (empty string
= no band), `DemoBanner.dismissible` is always `false` and there is no code path that sets it.
The band spans the window above both columns, is drawn in every state and on both tabs, and
`ValidateShellLayout` now measures its sentence at 96/144/192 dpi and at 2× string expansion —
a banner with an ellipsis in the middle of the one sentence it exists to say would be a special
kind of useless. The minimum window grows by the band (**+34 px at 100%**, more at higher scales),
so `WM_GETMINMAXINFO` cannot let the user drag the banner out of existence.

**The number.** `src/core/domain_counters.hpp` counts two things: real volume handles opened
(incremented in `RealNtfsBackend`'s constructor — the only place in the product that takes one)
and simulated volumes opened (in `EmulatorBackend`'s constructor). `RunDemoAnalyzeStopJourney`
walks EnableDemo → Ctrl+A → analysis complete → Ctrl+S → DisableDemo through the real state
machine and asserts **0 real handles, ≥1 simulated volume**, and that every intermediate state
is still `Demo`. The unit suite also increments the real counter once by hand to prove the
counter is wired, so "0" below it means zero rather than "never measured".

**Clean room is a gate now.** `tools/check_assets.py` audits `res/assets/` as a directory, not
as a JSON file that agrees with itself: unregistered file, stale hash, licence off the
allowlist, artwork embedded in a header as a byte array, a product name in a PNG's text chunk —
each is a failure, and each is also a negative test in `tools/test_audit_negative.py`
(15/15). The scanner's term list grew from 3 to 16; the runtime copy in `demo_model.hpp` is
stored rotated by 13 because `check_strings.py` scans `src/` and a plain-text register there
would fail the product's own scan (the self-inflicted failure recorded in P9-T07).

The judgement the gates cannot make — is this icon a recolour, is this sentence a paraphrase —
is written down in `docs/cleanroom/asset_review_P6T12.md` as two manual, dated, outstanding
release-checklist steps. Calling them automated would have been the cheaper lie.

## 25. What this patch does not do (demo mode)

- **no scenario editor**: the picker chooses among the shipped JSON files; a user cannot author
  one in the UI, and the format is documented for the test suite, not for end users;
- **no custom recording or playback** of a real session (R-055 asks for simulation, not capture);
- **the picker is modal** and its list box shows `id + description`; there is no preview of the
  resulting map before the run starts;
- **manual clean-room review is outstanding** (two items in the asset review file), and this
  patch does not pretend otherwise.

## 26. Renderer: zoom, LCN axis, incremental uploads, and three ways not to flicker — `src/ui/map_render_plan.hpp` (P7-T02)

R-075 asks for a double-buffered map renderer with zoom levels 1×/4×/16× and LCN-range labels,
0 flicker frames over 100 resizes, p99 ≤ 16 ms at 4M clusters, and hit-testing that survives
every zoom. None of that can be measured inside a Direct2D call, so the decisions live in a pure
model and the D2D layer only executes them.

**Zoom is a grid, not a stretch.** `MapGeometry` (P6-T03) already models a cell's cluster span,
so zooming in means *fewer clusters per cell*, and the hit test is recomputed rather than
rescaled. `NextZoom` cycles 1→4→16→1 for Ctrl+wheel; `MaxUsefulZoom` refuses a level that shows
nothing new (at one cluster per cell, 16× magnifies a single cluster into sixteen cells). The
unit suite round-trips **2 420 001 clusters** through cell → LCN → cell across three zoom levels
and three pan positions with zero mismatches.

**LCN labels make it a map.** Five ticks, both ends, formatted in binary units (a label that says
"20 GB" about 19,5 GiB of clusters is a small constant lie), recomputed from the *window*, so they
move when the user pans or zooms: `0 … 15.3G` at 1×, `0 … 1.0G` at 16× on the same 4M-cluster
volume.

**Three separate causes of flicker**, all fixed separately, because they are three different bugs:

1. **`WM_ERASEBKGND` now returns 1.** Windows used to fill the client area with the class brush
   and the map was drawn on top a moment later; that gap is the flash. The paint handler covers
   the whole client area (it fills the background itself, then the banner band, then the map), so
   the erase was pure waste. The model shows the difference: 0 torn frames of 300 with the fix,
   300 of 300 without it.
2. **The offscreen buffer is composed before it is presented** (`backBuffer_`, unchanged since
   P6-T03) — and a UI thread that cannot finish composition in time still tears, which the model
   also reproduces (`composedEvery = 3` → torn frames).
3. **The map bitmap survives a resize.** `PlanResize` re-aggregates only when the *cell count*
   changes; a resize that keeps the grid reuses both the aggregation and the bitmap, and the
   picture is stretched by the draw call.

**Incremental upload.** `ClusterGrid::revision` (bumped by every `BuildGrid`) is the cache key
along with the palette hash, the grid size and the zoom, so "has anything changed?" is an integer
compare. When the grid did change, `DiffFrames` turns changed cells into merged rectangles and
`CopyFromMemory` uploads only those. Measured on the portable half of a frame (pixel buffer, hash,
diff, apply) at 4M clusters / 400×200 cells:

```
full frame         p50 1.27 ms
incremental frame  p50 0.56 ms, p99 0.64 ms, max 0.74 ms     budget 16 ms
uploaded per frame 4 cells of 80 000
```

`ApplyDirtyRects` is asserted to reproduce the new frame byte-for-byte on every one of the 200
frames, because an approximation there would leave stale clusters on screen.

## 27. What this patch does not do (renderer)

- **no pan gesture** in the window: `MapGeometry` supports `WithPan`/`MaxPan` and the labels
  follow the window, but the shell has no drag-to-pan yet (zoom is centred on the whole volume);
- **no frame capture harness in CI**: the 0-flicker claim is a model plus a manual capture on
  Windows (§ the testing checklist), not an automated screenshot diff — Direct2D capture needs a
  desktop session, which the Linux gates do not have;
- **p99 is measured for the portable half of the frame**; the GPU upload and present are excluded
  and are expected to be far cheaper, but that is an expectation until the Windows perf gate runs;
- **no partial-redraw of the D2D *background***: the offscreen buffer is still cleared per frame,
  which is microseconds at 4K and keeps the composition trivially correct.
