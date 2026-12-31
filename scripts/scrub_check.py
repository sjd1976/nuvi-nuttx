#!/usr/bin/env python3
"""Pre-publish privacy, IP, and hygiene audit for nuvi-nuttx.

Scans the working tree (excluding .git and gitignored build/blob dirs) plus
git commit metadata across the superproject and submodules for:
  - Proprietary binary files (.gcd, gps_dsp.bin, gpsA/B.bin, bc5ps.bin, fw_*.bin, .img)
  - Generic local paths (/home/<user>, legacy ~/nuvi52 or ~/nuvi1390 paths, *.lan hostnames)
  - Private device identifiers (Garmin OUI BT addresses, pairing files, GPS/BT logs)
  - Any additional local regexes provided via --extra-patterns FILE (or private/scrub_extra.txt)
  - Dirty git author/committer metadata

Exits 0 on clean pass, 1 if any finding is detected.
"""
import argparse
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

FORBIDDEN_FILENAMES = {
    "gps_dsp.bin", "gpsa.bin", "gpsb.bin", "bc5ps.bin", "fw_all.bin",
    "fw_02bd.bin", ".bt_pair.bin", ".gps_state.bin", "btlog.txt", "gpslog.txt",
    "powerlog.txt", "crash.txt",
}
FORBIDDEN_EXTS = {".gcd", ".img", ".nvu", ".slot", ".elf", ".map"}
SKIP_DIRS = {".git", "private", "blobs", "firmware", "captures", "staging", "__pycache__"}
# Gitignored private local context for coding agents (never committed): not part of the public tree.
SKIP_FILES = {"CLAUDE.local.md", "GEMINI.md"}
STRICT_FORBIDDEN_DIRS = {"private", "blobs", "firmware", "captures", "staging", "docs/agents"}
STRICT_FORBIDDEN_FILES = {"CLAUDE.local.md", "GEMINI.md", "CLAUDE.md", "AGENTS.md", "BLOG_POST.md"}
HELD_REF_EXEMPT_FILES = {".gitignore", "scripts/export_public.py", "scripts/scrub_check.py", "scripts/wt.sh"}
BASE_HELD_REFS = ["CLAUDE.md", "AGENTS.md", "CLAUDE.local.md", "GEMINI.md", "BLOG_POST.md", "docs/agents"]

GENERIC_TEXT_PATTERNS = [
    ("local home path", re.compile(r"/home/[a-z0-9_-]+", re.I)),
    ("local .lan hostname", re.compile(r"\b[a-z0-9_-]+\.lan\b", re.I)),
    ("legacy workspace path", re.compile(r"~/nuvi(?:52|1390)|\$HOME/nuvi(?:52|1390)")),
    ("Garmin BT OUI address", re.compile(r"\b(?:00:05:4[fF]|10:[cC]6:[fF][cC]):[0-9a-fA-F]{2}:[0-9a-fA-F]{2}:[0-9a-fA-F]{2}\b")),
    ("local scratchpad path", re.compile(r"/tmp/claude-")),
    ("AI session trailer", re.compile(r"Claude-Session:", re.I)),
    ("non-UTC timestamp", re.compile(r"\b\d{4}-\d{2}-\d{2}[ T]\d{2}:\d{2}:\d{2}(?:\.\d+)?\s+[-+](?!00:?00)\d{2}:?\d{2}\b")),
]

GENERIC_META_PATTERNS = [
    ("local .lan hostname", re.compile(r"\b[a-z0-9_-]+\.lan\b", re.I)),
    ("AI session trailer", re.compile(r"Claude-Session:", re.I)),
]

# Stock firmware placeholder BD_ADDR template (not a unit address)
ALLOWED_LINE_SNIPPETS = {
    "00:05:4F:40:00:00",
    "00:05:4f:40:00:00",
}


def load_extra_patterns(path):
    pats = []
    if not path or not os.path.isfile(path):
        return pats
    with open(path, "r", encoding="utf-8") as f:
        for raw in f:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            pats.append(("private pattern", re.compile(line, re.I)))
    return pats


def load_hold_paths(path):
    if not path or not os.path.isfile(path):
        return []
    with open(path, "r", encoding="utf-8") as f:
        return [ln.strip() for ln in f if ln.strip() and not ln.startswith("#")]


def build_held_ref_patterns(hold_paths):
    pats = []
    for ref in BASE_HELD_REFS:
        pats.append(("held path reference", re.compile(re.escape(ref), re.I)))
    for hp in hold_paths:
        norm = hp.rstrip("/")
        pats.append(("held path reference", re.compile(re.escape(norm), re.I)))
        bn = os.path.basename(norm)
        if bn and "." not in bn:
            pats.append(("held path reference", re.compile(r"\b" + re.escape(bn) + r"/", re.I)))
    return pats


def is_binary(path):
    try:
        with open(path, "rb") as f:
            chunk = f.read(4096)
        return b"\x00" in chunk
    except OSError:
        return True


def scan_files(base, text_patterns, extra_patterns, only_paths=None, held_patterns=None):
    findings = []
    if only_paths is not None:
        candidates = [os.path.join(base, p) for p in only_paths]
    else:
        candidates = []
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
            for fn in filenames:
                candidates.append(os.path.join(dirpath, fn))

    for path in candidates:
        if not os.path.isfile(path):
            continue
        rel = os.path.relpath(path, ROOT)
        bn = os.path.basename(path).lower()
        ext = os.path.splitext(bn)[1]
        if bn in FORBIDDEN_FILENAMES or ext in FORBIDDEN_EXTS:
            findings.append(f"[FORBIDDEN FILE] {rel}")
            continue
        if is_binary(path):
            if rel.startswith("docs/images/") and ext in (".jpg", ".png"):
                # Photos are allowed only stripped (exiftool -all=): EXIF/XMP can carry GPS, camera serials.
                with open(path, "rb") as f:
                    head = f.read(1 << 16)
                if b"Exif\x00\x00" in head or b"<x:xmpmeta" in head or b"eXIf" in head:
                    findings.append(f"[IMAGE METADATA] {rel} (strip with exiftool -all=)")
                continue
            if bn not in ("earth512.rgb565",):
                findings.append(f"[UNEXPECTED BINARY] {rel}")
            continue
        try:
            text = open(path, "r", encoding="utf-8", errors="ignore").read()
        except OSError:
            continue
        # For scrub_check.py itself, still run all private extra_patterns (never skip those!)
        if rel == "scripts/scrub_check.py":
            pats = extra_patterns
        else:
            pats = text_patterns + extra_patterns
            if held_patterns and rel not in HELD_REF_EXEMPT_FILES:
                pats = pats + held_patterns
        for lineno, line in enumerate(text.splitlines(), 1):
            if any(s in line for s in ALLOWED_LINE_SNIPPETS):
                continue
            for label, pat in pats:
                if pat.search(line):
                    findings.append(f"[{label}] {rel}:{lineno}: {line.strip()[:120]}")
    return findings


def scan_git_meta(repo, rev_range, meta_patterns):
    findings = []
    if not os.path.exists(os.path.join(repo, ".git")):
        return findings
    rel_repo = os.path.relpath(repo, ROOT)
    cmd = ["git", "-C", repo, "log", "--format=%H %an <%ae> %cn <%ce> %s%n%b"]
    if rev_range:
        cmd.append(rev_range)
    try:
        out = subprocess.check_output(cmd, text=True, stderr=subprocess.DEVNULL)
    except subprocess.CalledProcessError:
        return findings
    for line in out.splitlines():
        for label, pat in meta_patterns:
            if pat.search(line):
                findings.append(f"[{label}] git({rel_repo}): {line.strip()[:120]}")
    # Commit dates must be UTC: a local offset (e.g. -0800) is a location hint.
    cmd = ["git", "-C", repo, "log", "--format=%h %ad %cd", "--date=format:%z"]
    if rev_range:
        cmd.append(rev_range)
    try:
        out = subprocess.check_output(cmd, text=True, stderr=subprocess.DEVNULL)
    except subprocess.CalledProcessError:
        out = ""
    for line in out.splitlines():
        h, az, cz = line.split()
        if az != "+0000" or cz != "+0000":
            findings.append(f"[NON-UTC COMMIT DATE] git({rel_repo}): {h} author {az} committer {cz} (commit with TZ=UTC)")
    return findings


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--strict", action="store_true", help="fail if private/blobs/firmware/captures dirs exist")
    ap.add_argument("--extra-patterns", help="path to local gitignored file of extra regexes (one per line)")
    ap.add_argument("--hold-paths", help="path to local file of held paths (one per line) checked in --strict mode")
    args = ap.parse_args()

    extra_path = args.extra_patterns
    if not extra_path:
        default_extra = os.path.join(ROOT, "private", "scrub_extra.txt")
        if os.path.isfile(default_extra):
            extra_path = default_extra
    extra_patterns = load_extra_patterns(extra_path)
    meta_patterns = GENERIC_META_PATTERNS + extra_patterns
    hold_paths = load_hold_paths(args.hold_paths)
    held_patterns = build_held_ref_patterns(hold_paths) if args.strict else []

    findings = []
    if args.strict:
        for d in sorted(STRICT_FORBIDDEN_DIRS):
            if os.path.exists(os.path.join(ROOT, d)):
                findings.append(f"[FORBIDDEN DIR IN PUBLIC EXPORT] {d}/")
        for fn in sorted(STRICT_FORBIDDEN_FILES):
            if os.path.lexists(os.path.join(ROOT, fn)):
                findings.append(f"[FORBIDDEN FILE IN PUBLIC EXPORT] {fn}")
        for hp in hold_paths:
            if os.path.lexists(os.path.join(ROOT, hp)):
                findings.append(f"[FORBIDDEN HELD PATH IN PUBLIC EXPORT] {hp}")

    # 1. Scan top-level repo (excluding nuttx/ and apps/ upstream files)
    for entry in os.listdir(ROOT):
        if entry in SKIP_DIRS or entry in SKIP_FILES or entry in ("nuttx", "apps"):
            continue
        p = os.path.join(ROOT, entry)
        if os.path.isfile(p):
            findings.extend(scan_files(ROOT, GENERIC_TEXT_PATTERNS, extra_patterns, [entry], held_patterns))
        elif os.path.isdir(p):
            findings.extend(scan_files(p, GENERIC_TEXT_PATTERNS, extra_patterns, held_patterns=held_patterns))

    # 2. Scan our changed files in nuttx/ and apps/
    for sub in ("nuttx", "apps"):
        subpath = os.path.join(ROOT, sub)
        if not os.path.isdir(os.path.join(subpath, ".git")):
            continue
        try:
            changed = subprocess.check_output(
                ["git", "-C", subpath, "diff", "--name-only", "master..HEAD"],
                text=True,
            ).splitlines()
        except subprocess.CalledProcessError:
            changed = []
        findings.extend(scan_files(subpath, GENERIC_TEXT_PATTERNS, extra_patterns, changed, held_patterns))
        findings.extend(scan_git_meta(subpath, "master..HEAD", meta_patterns))

    # 3. Scan top-level git history
    findings.extend(scan_git_meta(ROOT, None, meta_patterns))

    if findings:
        print(f"SCRUB CHECK FAILED ({len(findings)} finding(s)):")
        for f in findings:
            print(" ", f)
        sys.exit(1)
    print(f"SCRUB CHECK PASSED: 0 findings ({len(extra_patterns)} extra private pattern(s) checked).")


if __name__ == "__main__":
    main()
