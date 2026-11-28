# The four $MFT tiers, and what each one actually does

## MftReport (P5-T01)

Everything the report-only tier hands over is built by one function from a
snapshot, `BuildMftReport` (src/interfaces/mft_report.hpp), so the CLI, the map
and the tests cannot disagree:

```
MFT report:
  fragments: 3 | $MFT 256 clusters from LCN 16
  mirror: LCN 4096 (not movable in this version)
  zone: [16..1040) 1,024 clusters: free 768 (75.00%), $MFT 256, user 0
  records: 1,024 in use of 4,096 (3,072 free)
  zone accounting: exact (free + $MFT + user = 1,024 vs zone 1,024)
  map: free 6,936, free in $MFT zone 768, used (fragmented file) 228, $MFT 256, $MFTMirr 4
```

The accounting line is a check, not decoration: `free + $MFT + user` must equal
the zone exactly, and the report prints `MISMATCH` when it does not. A zone report
whose numbers do not add up is worse than no report, because every tier decision
is built on top of them.

Record usage comes from the table itself, not from the file list: the `$MFT` scan
already walks every record segment and knows which are in use (`recordsUsed`), so
the real backend reports in-use records from the scan and free = total - in-use.
Counting the files that survived path composition instead would report the number
of *reachable* files and call it record usage (V-04).

### When the table's own layout cannot be read

Opening `$MFT` by id and asking the volume for its retrieval pointers is refused
on a real volume - the same access-mask trap that hid the extent census for so
long. The scan has already read the table's record 0, and record 0 describes the
table's own run list, so the report uses that:

```
MftExtentsFromRecord0 runs=1
```

The distinction matters because "0 fragments" is a legitimate answer for a healthy
table. When neither path produces a layout, the report prints `fragments:
unreadable` instead of a number nobody measured, and `MftReport::layoutReadable`
carries the same fact for anything that draws it.

The zone's three parts are computed the same way: free clusters come from the
bitmap, `$MFT` clusters from the table's run list, and user clusters as the
remainder. Leaving the last two at zero - as the first version did - made the
report's own accounting check say `MISMATCH` on a volume where nothing was wrong
(51,220 free of 51,232, with 12 clusters of user files inside).

## Map categories (P5-T01, R-066)

`BuildMapModel` (src/reporting/map_categories.hpp) classifies every cluster once,
starting from the bitmap - which is the authority on allocated/free - and then
overlaying metadata, user files and the zone:

| Category | Meaning |
|---|---|
| `free` | unallocated |
| `free in $MFT zone` | unallocated, inside the reservation (what Tier 2 protects) |
| `used (fragmented file)` | allocated to a file with more than one extent |
| `user file in $MFT zone` | the thing evacuation moves out |
| `$MFT` | `$MFT::$DATA` itself |
| `$MFTMirr` | the mirror |

The SVG renderer that produces the documentation images now asks this model for
its colours instead of keeping a second copy of the rules, so `$MFT` and `$MFTMirr`
appear as themselves; before, metadata was painted as ordinary "used" clusters and
the table was invisible on the map. The category counts partition the volume
exactly - `TestMapCategoriesCoverEveryCluster` asserts that the counts sum to the
cluster count, that the `$MFT` count equals the sum of the table's extents, and
that the `$MFTMirr` count equals the mirror's.



P5-T02…T05. The tiers are not levels of aggressiveness: they are four different
answers to "the master file table is fragmented and the zone around it is full of
user files".

| Tier | What it does | What it writes | When it is used |
|---|---|---|---|
| 1 | Moves `$MFT::$DATA` online, one extent at a time | metadata, with a checkpoint before every extent | requested, permitted by the volume, **and** confirmed by the operator |
| 2 | Clears the space next to `$MFT` so future growth is contiguous | user data only | requested, or Tier 1 is not permitted here |
| 3 | Reports: fragments, zone, mirror, record usage | nothing | requested, Tier 1 without confirmation, or Tier 4 requested |
| 4 | Boot-time move | — | never in v1 (R-014); requesting it yields Tier 3 |

## Selection is a decision, not a preference

`SelectMftTier` (src/engine/mft_strategy.hpp) is a pure function of the requested
tier, the confirmation flag and the volume's capabilities:

| Requested | Capability | Confirmed | Effective | Why |
|---|---|---|---|---|
| 1 | yes | yes | 1 | as asked |
| 1 | yes | no | 3 | silence is not consent for the one file Windows protects |
| 1 | no | — | 2 | the volume will not allow it; Tier 2 reaches a similar result without touching metadata |
| 2 | — | — | 2 | as asked |
| 3 | — | — | 3 | as asked |
| 4 | — | — | 3 | not available in this version |

The CLI passes the **effective** tier to the planner, so a downgrade cannot be
smuggled back in as a request further down.

## Tier 1: the rules that make it safe

* **A checkpoint before every extent.** Not the 30-second timer, not every
  thousand moves: one durable journal commit per `$MFT` extent. Tier 1 plans a
  handful of extents, so the cost is nil and the recovery point is exact.
* **`$MFTMirr` is never moved.** The planner does not select it and the policy
  gate rejects metadata, but the executor refuses it as well — a hand-built plan
  naming the mirror is skipped and logged, not trusted to have been filtered
  twice. The outcome carries `mftMirrMoves`, which must be 0.
* **An error downgrades, a verification mismatch aborts.** If the move ioctl
  fails (after its three attempts) nothing was written for that extent, so the
  strategy degrades to Tier 2 and the remaining metadata steps are recorded as
  skipped — no user data is at risk, and the run does not pretend to have done
  the job. If instead the move *succeeds* and the post-move read-back disagrees,
  the run aborts: the state of the metadata is then unknown, and continuing to
  write is exactly the wrong response.
* **A sealed journal is not sealed on downgrade.** The run continues (to record
  the skips), so sealing there would turn the downgrade into a hard failure.

## Tier 2: measured, not asserted

`SimulateGrowthExtents` answers "how many extents would `$MFT` need after growing
by N clusters, given the free runs as they are now". Growth appends at the
table's tail only when the cluster right after it is free; otherwise every step
lands in a new extent. The acceptance target is ≤ 1 added extent after clearing
the adjacent space, against ≥ 3 in the control.

Because Tier 2 never selects `$MFT` or `$MFTMirr`, they appear in the skip report
that used to be noise:

```
MFT tier: 2 (indirect) - tier 2 completed
Plan: 2 file(s) selected for work but dropped before moving:
  - $MFT: MetadataFile
  - $MFTMirr: MetadataFile
```

That is the evidence for "0 metadata moves", printed rather than claimed.

### Measured on the emulator, Tier 2 on a zone-filled volume

```
MFT tier: 2 (indirect) - tier 2 completed
Zone: 614 of 614 user-file clusters evacuated (100.00%), 0 metadata moves
Plan: 2 file(s) selected for work but dropped before moving:
  - $MFT: MetadataFile
  - $MFTMirr: MetadataFile
```

Against the ≥ 80% criterion, with the two metadata skips printed as the evidence
that nothing else was touched.

## Zone evacuation (P5-T05)

User-file clusters inside `[zoneStart, zoneEnd)` are counted from the before and
after snapshots, metadata excluded. The acceptance criterion is ≥ 80% freed:

```
Zone: 512 of 640 user-file clusters evacuated (80.00%), 0 metadata moves
```

The tool never writes the registry. Guidance (string `IDS_MFT_ZONE_GUIDANCE`)
says what to run (`fsutil behavior query mftzone`), that changing it requires a
restart, and that it affects future growth only — never that it can be resized
retroactively, which it cannot (D-14, V-05).

## Report fields

Tier 3's "report only" is only useful with all six fields present, so the MFT
line carries them unconditionally:

```
MFT: 3 fragment(s), mirror @ 4096, records 1,024/4,096 used (3,072 free),
     Zone [16..1040) free 768 / occupied 256 clusters
```

## Test coverage

| Test | What it proves |
|---|---|
| `TestMftTierSelection` | all six selection cases, including "no consent → report only" |
| `TestMftGrowthSimulation` | contiguous append scores 1 extent; three distant runs score 4 |
| `TestMftTier1DirectEndToEnd` | one move per extent, one checkpoint per move, 0 mirror moves, table consolidated to one extent with unchanged size |
| `TestMftTier1DowngradeOnFailure` | persistent failure downgrades to Tier 2, run still succeeds, table and every user file unchanged |
| `TestMftTier3ReportsWithoutMoving` | 0 moves, 0 backend move calls, all six fields present |
| `TestMftZoneEvacuation` | ≥ 80% of user clusters evicted from the zone, metadata untouched |

Note on faults: the executor retries a failed move three times, so a single
injected error is absorbed by the retry and never reaches the downgrade path —
which is the desired behaviour for a transient failure. The downgrade test
therefore injects one fault per attempt.
