#!/usr/bin/env python3
"""P6-T12 — clean-room review of every shipped asset (R-001, R-089).

Acceptance:
  (2) 100% of shipped assets have provenance + licence + hash;
  (3) 0 competitor names/strings/logos in resources.

`tools/check_licences.py` (P9-T08) already verifies that entries *listed* in
`res/assets/asset_register.json` match the files on disk. That leaves the other half of the
question open: a file under `res/assets/` that nobody registered, an embedded bitmap pasted
into a C++ header, or an icon whose hash changed after the register was written all pass a
"register matches itself" check.

This tool audits the directory, not the JSON:

  * every file under res/assets/ is registered, and every register entry has a file;
  * author, source and licence exist, the licence is on the asset allowlist, and the sha256
    recomputed from the file matches the register;
  * no two registered assets share a hash;
  * no binary blob is embedded in src/ or res/ (a byte array or a base64 run long enough to be
    artwork) — the way an icon usually gets in when the build system is inconvenient;
  * no shipped asset carries text that appears in the clean-room register (a PNG's text chunk
    or an SVG's title can name another product);
  * the C++ copy of the register in src/ui/demo_model.hpp agrees with the JSON, so the
    in-app "About" panel cannot show a different provenance than the audit.

Exit codes: 0 pass, 1 findings.
"""
import hashlib
import json
import pathlib
import re
import sys

REPO = pathlib.Path(__file__).resolve().parent.parent
ASSET_DIR = REPO / "res" / "assets"
REGISTER = ASSET_DIR / "asset_register.json"
ALLOWED_LICENCES = {"Apache-2.0", "MIT", "BSD-2-Clause", "BSD-3-Clause", "CC0-1.0", "Zlib", "ISC"}

# Kept in this file only: the scanner does not scan tools/, and the terminology register
# records why a list that trips its own scan is unusable.
FORBIDDEN_TERMS = [
    "defraggler", "piriform", "ccleaner", "auslogics", "iobit", "smartdefrag", "perfectdisk",
    "diskeeper", "ultradefrag", "jkdefrag", "puran", "mydfrag", "raxco", "condusiv",
    "ashampoo", "glary",
]

# An embedded image: either a long run of hex/char escapes or a base64 block with no prose in it.
EMBEDDED_BLOB = re.compile(
    r"(\\x[0-9A-Fa-f]{2}){64,}"                      # escaped byte arrays
    r"|(0x[0-9A-Fa-f]{2},\s*){64,}"                    # C arrays of bytes
    r"|(?:[A-Za-z0-9+/]{120,}={0,2})"                  # base64 runs
)

# Printable runs long enough to be a word rather than a float constant.
TEXT_RUN = re.compile(rb"[\x20-\x7e]{6,}")


def asset_files():
    if not ASSET_DIR.is_dir():
        return []
    return sorted(p for p in ASSET_DIR.rglob("*") if p.is_file() and p.name != "asset_register.json")


def sha256_of(path):
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def check_register(errors):
    if not REGISTER.is_file():
        errors.append("res/assets/asset_register.json is missing")
        return {}
    try:
        data = json.loads(REGISTER.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        errors.append(f"res/assets/asset_register.json does not parse: {exc}")
        return {}
    entries = data.get("assets")
    if not isinstance(entries, list) or not entries:
        errors.append("res/assets/asset_register.json has no assets array")
        return {}

    by_file = {}
    hashes = {}
    for entry in entries:
        if not isinstance(entry, dict):
            errors.append("asset_register.json contains a non-object entry")
            continue
        name = entry.get("file", "")
        if not name:
            errors.append("asset_register.json contains an entry with no file")
            continue
        if name in by_file:
            errors.append(f"{name}: registered twice")
        by_file[name] = entry
        for field in ("author", "source", "license", "sha256"):
            value = entry.get(field)
            if not isinstance(value, str) or not value.strip():
                errors.append(f"{name}: register entry has no {field}")
        licence = entry.get("license", "")
        if licence and licence not in ALLOWED_LICENCES:
            errors.append(f"{name}: licence '{licence}' is not on the asset allowlist")
        digest = entry.get("sha256", "")
        if digest:
            if not re.fullmatch(r"[0-9a-f]{64}", digest):
                errors.append(f"{name}: sha256 is not 64 lowercase hex characters")
            elif digest in hashes:
                errors.append(f"{name}: shares a sha256 with {hashes[digest]}")
            else:
                hashes[digest] = name
    return by_file


def check_files(by_file, errors):
    files = asset_files()
    if not files:
        errors.append("res/assets/ contains no shipped assets")
    seen = set()
    for path in files:
        rel = path.relative_to(REPO).as_posix()
        seen.add(rel)
        entry = by_file.get(rel)
        if entry is None:
            errors.append(f"{rel}: shipped but not registered (provenance unknown)")
            continue
        digest = sha256_of(path)
        if entry.get("sha256") != digest:
            errors.append(f"{rel}: sha256 does not match the file on disk "
                          f"(register {entry.get('sha256', '?')[:12]}..., actual {digest[:12]}...)")
    for rel in by_file:
        if rel not in seen:
            errors.append(f"{rel}: registered but not on disk")
    return files


def check_no_embedded_blobs(errors):
    roots = [REPO / "src", REPO / "res"]
    checked = 0
    for root in roots:
        for path in sorted(root.rglob("*")):
            if path.suffix not in (".hpp", ".h", ".cpp", ".rc", ".json", ".svg", ".md"):
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            checked += 1
            for match in EMBEDDED_BLOB.finditer(text):
                rel = path.relative_to(REPO).as_posix()
                errors.append(f"{rel}: embedded binary blob "
                              f"({len(match.group(0))} bytes) — artwork belongs under res/assets "
                              f"with a provenance entry")
                break
    return checked


def check_asset_text(errors, files):
    """A picture cannot name another product to the user, but its metadata can."""
    for path in files:
        if path.suffix.lower() not in (".svg", ".png", ".ico", ".txt", ".md"):
            continue
        raw = path.read_bytes()
        rel = path.relative_to(REPO).as_posix()
        lowered = raw.lower()
        for term in FORBIDDEN_TERMS:
            if term.encode() in lowered:
                errors.append(f"{rel}: contains the clean-room term '{term}'")
        for run in TEXT_RUN.findall(raw):
            text = run.decode("ascii", "replace").lower()
            for term in FORBIDDEN_TERMS:
                if term in text:
                    errors.append(f"{rel}: text chunk contains '{term}'")


def check_code_register_agrees(by_file, errors):
    """src/ui/demo_model.hpp carries the same register for the About panel and the unit test."""
    header = REPO / "src" / "ui" / "demo_model.hpp"
    if not header.is_file():
        errors.append("src/ui/demo_model.hpp is missing (the in-code register lives there)")
        return
    text = header.read_text(encoding="utf-8")
    for rel, entry in by_file.items():
        digest = entry.get("sha256", "")
        if digest and digest not in text:
            errors.append(f"{rel}: sha256 {digest[:12]}... is in the JSON but not in demo_model.hpp")
        if rel not in text:
            errors.append(f"{rel}: is in the JSON but not in demo_model.hpp")


def main() -> int:
    errors = []
    by_file = check_register(errors)
    files = check_files(by_file, errors)
    scanned = check_no_embedded_blobs(errors)
    check_asset_text(errors, files)
    check_code_register_agrees(by_file, errors)

    if errors:
        for line in errors:
            print(f"  FAIL {line}")
        print(f"check_assets.py: FAIL ({len(errors)} findings)")
        return 1
    print(f"check_assets.py: PASS — {len(files)} shipped assets, provenance + licence + sha256 verified; "
          f"0 embedded blobs in {scanned} source files; 0 clean-room terms in resources.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
