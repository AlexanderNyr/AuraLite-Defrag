# AuraLite-Defrag — CLI Reference

```
auralite-cli <verb> [options]
auralite-cli --help
```

Every option, verb and exit code below was verified against the current build.
Where the implementation and an older document disagreed, the implementation
won and the document was corrected — see "Documented vs actual" at the end.

---

## Verbs

| Verb | Purpose |
|---|---|
| `analyze` | Read geometry, bitmap, `$MFT` zone and fragment counts. Read-only. |
| `defrag` | Full defragmentation. Refused on solid-state media. |
| `quick` | Defragment only heavily fragmented files, within a bounded budget. |
| `free-space` | Consolidate fragmented free space. |
| `move-large` | Relocate large files toward the end of the volume. |
| `file` | Defragment a single file. Requires `--target`. |
| `folder` | Defragment a folder subtree. Requires `--target`. |
| `mft` | Analyse or optimise `$MFT` under the tiered strategy. |
| `status` | Print a volume and MFT status summary. |
| `export` | Write an analysis or file list to CSV. Requires `--export-csv`. |

---

## Options

| Option | Argument | Applies to | Meaning |
|---|---|---|---|
| `--volume <vol>` | `D:` or `\\?\Volume{...}` | all real-volume verbs | Target NTFS volume. On non-Windows hosts only `--sim` works. |
| `--sim <scenario.json>` | path | all verbs | Run against the deterministic emulator; no disk is touched. |
| `--dry-run` | — | any writing verb | Compute and report the plan without moving clusters. |
| `--target <path>` | path | `file`, `folder` | File or folder to operate on. |
| `--exclude <pattern>` | glob / `category:` / ext | all | Add an exclusion rule. Repeatable. |
| `--mft-tier <1\|2\|3>` | 1, 2 or 3 | `mft` | MFT strategy tier. Default 3 (report-only). |
| `--confirm-mft` | — | `mft --mft-tier 1` | Required second confirmation for a direct `$MFT` move. |
| `--export-csv <path>` | path | `export`, others | Write an RFC 4180 CSV atomically. |
| `--config <path>` | path | all | Load a JSON config file. |
| `--journal <path>` | path | writing verbs | Journal file location. |
| `--format <text\|json>` | text or json | all | Output format. Default `text`. |
| `--max-files <n>` | positive integer | `analyze`, `status`, `export` | Read at most `n` files. The report then describes that sample and says so. Used to time a scan of a large volume without waiting for all of it. |
| `--log-level <lvl>` | debug, info, warn, error | all | Log verbosity. |
| `--help` | — | — | Print usage. |

---

## Exit codes

These are the values `MapErrorToCliExitCode` actually returns.

| Code | Meaning | Representative errors |
|---|---|---|
| **0** | Success | — |
| **1** | Unclassified runtime error | anything without a specific mapping |
| **2** | Invalid arguments, config or schema | `E_CONFIG_PARSE`, `E_CONFIG_SCHEMA`, `E_CONFIG_SIZE_LIMIT`, `E_CONFIG_DEPTH_LIMIT`, `E_CONFIG_PATH_TRAVERSAL`, unknown flag, missing `--target` |
| **3** | Cancelled | `E_INTERNAL_CANCELLED` (Ctrl+C) |
| **11** | Pre-flight refusal (volume state) | dirty, read-only, BitLocker-locked, unsupported filesystem, <5% free, volume inaccessible |
| **12** | Solid-state or unknown media refused, **or** internal policy violation | `E_PREFLIGHT_SSD_BLOCKED`, `E_INTERNAL_POLICY_VIOLATION` |
| **13** | Elevation required | `E_PREFLIGHT_NOT_ELEVATED` |
| **20** | Verification failed after a move | `E_VERIFY_EXTENT_MISMATCH`, `E_VERIFY_CHECKSUM_MISMATCH`, `E_VERIFY_READBACK_FAILED` |
| **21** | Journal error or recovery failure | `E_JOURNAL_CORRUPT_HEADER`, `E_JOURNAL_CRC_MISMATCH`, `E_JOURNAL_IO`, `E_JOURNAL_PLAN_HASH_MISMATCH`, `E_JOURNAL_SERIAL_MISMATCH` |

### Working with exit codes in scripts

```powershell
auralite-cli defrag --volume D: --dry-run
switch ($LASTEXITCODE) {
    0  { "plan computed" }
    12 { "drive is solid-state — analysis only, this is expected" }
    11 { "volume needs chkdsk or is read-only / locked / full" }
    13 { "run elevated" }
    default { "unexpected failure: $LASTEXITCODE" }
}
```

A refusal is not a crash: 11, 12 and 13 are policy decisions with a one-line
explanation on stderr and no partial work performed.

---

## Examples

### Analyse before committing to anything

```powershell
auralite-cli analyze --volume D: --format json
```

`--format json` emits a machine-readable summary suitable for monitoring.

When a plan selects files but cannot place them, the run says so instead of
reporting zeros:

```
Plan: 3 file(s) selected for work but dropped before moving:
  - data.vhdx: InsufficientContiguousSpace
```

`InsufficientContiguousSpace` is the common one on a crowded volume: the file
needs its whole size in *one* free run, and no run that large exists.

### Defragmenting one file, and reading the answer

```
auralite-cli file --volume D: --target "D:\big.db0" --dry-run
auralite-cli file --volume D: --target "D:\big.db0"
```

A single-file operation prints two lines the volume-wide verbs do not:

```
Scan: MftScan via $MFT handle (cache-coherent)
Target: files.7z.txt: 3 extent(s) before -> 1 extent(s) now (live read)
  vcn 0 + 462 @ lcn 16950489
```

`Scan` names the read path behind the report. `Target` is the file's own layout,
read straight from the filesystem after the moves - no snapshot, no census - so
it answers "did this file actually get defragmented?" even when the volume-wide
figures are dominated by other files. Running the same command again is safe: an
already-contiguous file plans no moves, the command exits 0 and prints
`Moves completed: 0`.


### The `mft` verb: tiers, confirmation, and what the report means

```
auralite-cli mft --volume D: --mft-tier 1 --confirm-mft
auralite-cli mft --volume D: --mft-tier 2
auralite-cli mft --volume D: --mft-tier 3
```

| Flag | Meaning |
|---|---|
| `--mft-tier 1` | move `$MFT` itself; requires `--confirm-mft` |
| `--mft-tier 2` | clear the space next to `$MFT`; no metadata is written |
| `--mft-tier 3` | report only (the default) |
| `--confirm-mft` | the confirmation Tier 1 needs; without it the run reports instead |

Tier 1 without `--confirm-mft` is not a mistake in the argument parser: it is a
refusal, and the run says so:

```
MFT tier: 3 (report only) - report only
Tier 1 moves $MFT itself. Re-run with --confirm-mft to allow it; reporting only for now.
```

Every `mft` run also prints the full report, with the zone accounting stated as a
check:

```
MFT report:
  fragments: 3 | $MFT 256 clusters from LCN 16
  mirror: LCN 4096 (not movable in this version)
  zone: [16..1040) 1,024 clusters: free 768 (75.00%), $MFT 256, user 0
  records: 1,024 in use of 4,096 (3,072 free)
  zone accounting: exact (free + $MFT + user = 1,024 vs zone 1,024)
  map: free 6,936, free in $MFT zone 768, used (fragmented file) 228, $MFT 256, $MFTMirr 4
```

`zone accounting` prints `MISMATCH` if the three parts do not add up to the zone,
and the `map` line uses the same categories as the rendered cluster map.

A completed Tier 1 reports its own accounting:

```
MFT tier: 1 (direct) - tier 1 completed
  $MFT extents moved: 3 with 3 checkpoint(s) | $MFTMirr moves: 0 (must be 0)
```

If an extent cannot be moved, the tier downgrades rather than aborting, and the
line reads `tier 1 downgraded to tier 2` — nothing else is written afterwards.
Zone evacuation is measured, not claimed:

```
Zone: 512 of 640 user-file clusters evacuated (80.00%), 0 metadata moves
```

### Choosing how the volume is scanned

Two engines produce the same analysis:

| Engine | How it works | Speed on the reference 160k-file HDD |
|---|---|---|
| `mft` (default) | reads `$MFT` once, sequentially, and parses the records | seconds for the scan itself |
| `handles` | opens every file and asks the volume for its layout | ~172 files/s, ~15 minutes |

The choice is an environment variable, not a flag, because it is a diagnostic
knob rather than a normal workflow:

```powershell
$env:AURALITE_SCAN_ENGINE = "handles"; auralite-cli analyze --volume D:
$env:AURALITE_SCAN_ENGINE = "mft";     auralite-cli analyze --volume D:
```

`auto` (the default) uses `mft` and silently falls back to `handles` if the file
table cannot be read. If `mft` is forced and fails, the failure is reported
instead of hidden.

`AURALITE_SCAN_WORKERS` (1-64) sets the number of concurrent layout reads used
by the `handles` engine; it has no effect on `mft`, which does not open files.

### Dry run, then the real thing

```powershell
auralite-cli defrag --volume D: --dry-run
auralite-cli defrag --volume D:
```

The dry run prints the same counters the real run will, including the projected
fragmentation percentage.

### Exclude a folder and an extension

```powershell
auralite-cli defrag --volume D: --exclude "D:\VMs\" --exclude "*.vhdx"
```

Verified effect on the 960-step reference scenario: excluding `*.log` drops the
plan to 642 moves, `*.zip` to 636.

### Report to CSV

```powershell
auralite-cli export --volume D: --export-csv D:\reports\frag.csv
```

The file starts with a UTF-8 BOM and a `SchemaVersion` column. Formula-like
names are defanged with a leading apostrophe.

### MFT: look, then escalate deliberately

```powershell
auralite-cli mft --volume D: --mft-tier 3            # report only (default)
auralite-cli mft --volume D: --mft-tier 2            # evacuate the zone
auralite-cli mft --volume D: --mft-tier 1 --confirm-mft   # direct $MFT move
```

Tier 1 additionally requires the backend to advertise the capability, which the
shipped NTFS backend does not.

### Simulator (any platform)

```powershell
auralite-cli defrag --sim tests\scenarios\SC-01.json
auralite-cli defrag --sim tests\scenarios\SC-14.json    # SSD refusal demo → exit 12
```

---

## Documented vs actual

The previous version of this file listed exit code **10** for "elevation
required" and **30** for "invalid arguments". Neither exists in the
implementation: elevation returns **13** and argument errors return **2**
(`error_catalog.cpp`). It also omitted code **1** and code **3**, and did not
mention `--exclude`, `--config`, `--log-level` or `--confirm-mft`. The table
above is the corrected one.

This is worth flagging rather than silently fixing: a script written against the
old table would have branched on an exit code the program can never produce, so
its error handling would never have run.
