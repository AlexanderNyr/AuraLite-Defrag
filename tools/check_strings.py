#!/usr/bin/env python3
"""Verify clean-room terminology and string discipline across the repository."""
import pathlib
import re
import sys

REPO = pathlib.Path(__file__).resolve().parent.parent

# P6-T12 widened the list: the original three names were the ones this project was most
# obviously at risk of resembling, not the only ones. The list lives here, in tools/, because
# tools/ is not scanned - a register that trips its own scan is unusable (see
# docs/cleanroom/terminology_register.md). src/ui/demo_model.hpp carries the same list
# rot13-encoded for runtime checks, and the unit suite decodes it to prove the two agree.
FORBIDDEN_TERMS = [re.compile(r"\b" + term + r"\b", re.IGNORECASE) for term in [
    "defraggler", "piriform", "ccleaner", "auslogics", "iobit", "smartdefrag", "perfectdisk",
    "diskeeper", "ultradefrag", "jkdefrag", "puran", "mydfrag", "raxco", "condusiv",
    "ashampoo", "glary",
]]

SCAN_DIRS = ["src", "res", "tests", "packaging", "docs"]

# Roots whose top-level *.md files are user-facing prose and must be scanned too.
SCAN_ROOT_FILES = ["README.md", "THIRD-PARTY.md", "NOTICE", "CONTRIBUTING.md", "LICENSE"]


def main() -> int:
    errors = []
    for sub in SCAN_DIRS:
        base = REPO / sub
        if not base.exists():
            continue
        for p in sorted(base.rglob("*")):
            if not p.is_file() or p.suffix not in (".h", ".hpp", ".cpp", ".rc", ".manifest", ".xml", ".iss", ".md", ".json", ".txt"):
                continue
            text = p.read_text(encoding="utf-8", errors="replace")
            for pat in FORBIDDEN_TERMS:
                for m in pat.finditer(text):
                    rel = p.relative_to(REPO).as_posix()
                    errors.append(f"{rel}: forbidden clean-room term '{m.group(0)}'")

    for name in SCAN_ROOT_FILES:
        p = REPO / name
        if not p.is_file():
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        for pat in FORBIDDEN_TERMS:
            for m in pat.finditer(text):
                errors.append(f"{name}: forbidden clean-room term '{m.group(0)}'")

    # Verify res/strings/ids.h IDs match res/strings/en-US.rc
    ids_h = (REPO / "res/strings/ids.h").read_text(encoding="utf-8")
    rc_txt = (REPO / "res/strings/en-US.rc").read_text(encoding="utf-8")
    defined_ids = set(re.findall(r"#define\s+(IDS_[A-Z0-9_]+)\s+\d+", ids_h))
    rc_ids = set(re.findall(r"^\s*(IDS_[A-Z0-9_]+)\s+\"", rc_txt, re.MULTILINE))
    missing_in_rc = sorted(defined_ids - rc_ids)
    if missing_in_rc:
        errors.append(f"res/strings/en-US.rc missing IDS entries: {missing_in_rc}")

    if errors:
        print("Clean-room / string check FAILED:", file=sys.stderr)
        for e in errors:
            print("  " + e, file=sys.stderr)
        return 1
    print(f"check_strings.py: PASS (0 clean-room violations; {len(defined_ids)} IDS_* entries verified).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
