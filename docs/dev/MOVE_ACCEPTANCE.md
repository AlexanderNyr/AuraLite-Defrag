# Move engine: acceptance on a real volume

Evidence that the single-file mover works end to end on the reference volume
(D:, 297.58 GB NTFS, 4 KB clusters, 160k files, WDC WD3200AAKX spinning disk).
Every figure below is from a run recorded on that machine, not from the emulator.

## 1. A file that only looked fragmented

`dsymutil` (Unity burst package cache) was reported as two extents:

```
vcn 0    + 7568 @ lcn 38431076
vcn 7568 + 2147 @ lcn 38438644
```

38431076 + 7568 = 38438644: one unbroken stretch of disk, stored as two adjacent
run-list entries - the shape `FSCTL_MOVE_FILE` leaves behind. The mover had done
its job; the census counted entries instead of discontinuities and kept planning
the same two moves.

After `MergeAdjacentExtents`:

```
Moves completed: 0 | Verified: 0 | Skipped: 0
Target: dsymutil: 1 extent(s) before -> 1 extent(s) now (live read)
  vcn 0 + 9715 @ lcn 38431076
```

Volume-wide effect of the same fix: `Fragmented` 14 -> 6, `2plus=` 14 -> 6,
`max=` 31 -> 22, volume fragmentation 34.14% -> 28.36%. Eight of the fourteen
"fragmented" files were never fragmented.

## 2. A genuinely fragmented file

`D:\files.7z.txt`, three extents in three unrelated places:

```
vcn 0  + 4   @ lcn 36601016
vcn 4  + 12  @ lcn 57310596
vcn 16 + 446 @ lcn 37953048
```

```
[100.00%] 3/3 moves, 462 clusters
Moves completed: 3 | Verified: 3 | Skipped: 0
Target: files.7z.txt: 3 extent(s) before -> 1 extent(s) now (live read)
  vcn 0 + 462 @ lcn 16950489
Files: 6 -> 5 fragmented | 2plus= 6 -> 5 | 1ext= 87556 -> 87557
```

All three moves landed in one free run, the census moved by exactly one, and the
data survived: the file's allocated cluster count is unchanged (462).

## 3. Re-running does nothing

```
Moves completed: 0 | Verified: 0 | Skipped: 0
Target: files.7z.txt: 1 extent(s) before -> 1 extent(s) now (live read)
```

Exit code 0, no journal rotation, no second pass over the same file.

## What this closes

* `FSCTL_MOVE_FILE` path: access masks, chunking, verification, journal intent
  records - exercised on real NTFS, not only in the emulator.
* The measurement: fragment count now means discontinuities, which is what
  `defrag.exe` counts, so the two tools can be compared.
* Idempotence: a completed operation is a no-op on the second run.

## What it does not close

* Files larger than roughly 64 MiB are untested at this point; the free-run
  allocator must find one run big enough for the whole file.
* Tier 1/2/3 placement and MFT zone evacuation (P5-T02..T05) are not implemented,
  so moves go to the first fitting free run rather than a chosen one.
