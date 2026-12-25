#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate relative Markdown links, #heading anchors, and basic privacy hygiene."""

import argparse
import os
import re
import sys
from pathlib import Path
from typing import Iterable, List, Set, Tuple

LINK_RE = re.compile(r"!?\[[^\]]*\]\(([^)\s]+)(?:\s+\"[^\"]*\")?\)")
HEADING_RE = re.compile(r"^(#{1,6})\s+(.+?)\s*#*\s*$")
FENCE_RE = re.compile(r"^\s*(`{3,}|~{3,})")

MAC_RE = re.compile(r"\b(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}\b")
PRIV_KEY_RE = re.compile(r"-----BEGIN (?:RSA |OPENSSH |EC |DSA )?PRIVATE KEY-----")
HOME_PATH_RE = re.compile(r"/home/[A-Za-z0-9_.-]+")
TOKEN_RE = re.compile(
    r"\b(?:ghp_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,}|"
    r"sk-[A-Za-z0-9]{20,}|AKIA[0-9A-Z]{16})\b"
)
SECRET_MARKER_RE = re.compile(
    r"(?i)\b(?:password|passwd|psk|loid|secret)\s*[:=]\s*['\"]?([^\s'\"<>]{6,})"
)

ALLOWED_IPS = {"192.168.5.1"}
SHA_RE = re.compile(r"^[0-9a-fA-F]{7,40}$")
SAFE_PLACEHOLDERS = {"<psk>", "<password>", "<token>", "<loid>", "changeme", "example"}


def github_slug(heading: str) -> str:
    """Convert a Markdown heading to a GitHub-compatible anchor slug."""
    text = heading.strip().lower()
    text = re.sub(r"`([^`]*)`", r"\1", text)
    text = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", text)
    text = re.sub(r"[^\w\s-]", "", text, flags=re.UNICODE)
    text = re.sub(r"\s+", "-", text.strip())
    return text


def iter_non_fenced_lines(text: str) -> Iterable[Tuple[int, str]]:
    """Yield (1-based lineno, line) skipping fenced code blocks."""
    in_fence = False
    fence_char = ""
    for lineno, line in enumerate(text.splitlines(), start=1):
        m = FENCE_RE.match(line)
        if m:
            ch = m.group(1)[0]
            if not in_fence:
                in_fence = True
                fence_char = ch
            elif ch == fence_char:
                in_fence = False
                fence_char = ""
            continue
        if not in_fence:
            yield lineno, line


def collect_anchors(path: Path) -> Set[str]:
    """Collect GitHub anchor slugs from headings in a Markdown file."""
    anchors: Set[str] = set()
    counts = {}
    text = path.read_text(encoding="utf-8", errors="replace")
    for _, line in iter_non_fenced_lines(text):
        m = HEADING_RE.match(line)
        if not m:
            continue
        base = github_slug(m.group(2))
        if not base:
            continue
        idx = counts.get(base, 0)
        counts[base] = idx + 1
        anchors.add(base if idx == 0 else f"{base}-{idx}")
    return anchors


def check_links(path: Path, anchor_cache: dict) -> List[str]:
    """Check relative Markdown links and #anchors in one file."""
    errors: List[str] = []
    text = path.read_text(encoding="utf-8", errors="replace")
    for lineno, line in iter_non_fenced_lines(text):
        for m in LINK_RE.finditer(line):
            raw = m.group(1)
            if raw.startswith(("http://", "https://", "mailto:", "tel:")):
                continue
            target_part, sep, anchor = raw.partition("#")
            target_path = path if not target_part else (path.parent / target_part).resolve()
            if not target_path.exists():
                errors.append(f"{path}:{lineno}: broken link '{raw}'")
                continue
            if sep and anchor and target_path.suffix.lower() == ".md":
                if target_path not in anchor_cache:
                    anchor_cache[target_path] = collect_anchors(target_path)
                if anchor.lower() not in anchor_cache[target_path]:
                    errors.append(f"{path}:{lineno}: broken anchor '{raw}'")
    return errors


def check_privacy(path: Path) -> List[str]:
    """Scan a file for MACs, private keys, tokens, /home/ paths, or secrets."""
    errors: List[str] = []
    text = path.read_text(encoding="utf-8", errors="replace")
    for lineno, line in enumerate(text.splitlines(), start=1):
        if MAC_RE.search(line):
            errors.append(f"{path}:{lineno}: potential MAC address")
        if PRIV_KEY_RE.search(line):
            errors.append(f"{path}:{lineno}: private key marker")
        if HOME_PATH_RE.search(line):
            errors.append(f"{path}:{lineno}: hardcoded /home/ path")
        if TOKEN_RE.search(line):
            errors.append(f"{path}:{lineno}: potential API token")
        for sm in SECRET_MARKER_RE.finditer(line):
            val = sm.group(1).strip()
            if val.lower() in SAFE_PLACEHOLDERS or val in ALLOWED_IPS or SHA_RE.match(val):
                continue
            errors.append(f"{path}:{lineno}: potential secret assignment")
    return errors


def default_files(root: Path) -> List[Path]:
    files: List[Path] = []
    for name in ("README.md", "TASK.md"):
        p = root / name
        if p.is_file():
            files.append(p)
    docs_dir = root / "docs"
    if docs_dir.is_dir():
        files.extend(sorted(docs_dir.glob("*.md")))
    return files


def main(argv: List[str] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--privacy", action="store_true", help="also run privacy scan")
    parser.add_argument("files", nargs="*", help="markdown files to check")
    args = parser.parse_args(argv)

    root = Path.cwd()
    paths = [Path(f).resolve() for f in args.files] if args.files else default_files(root)
    anchor_cache = {}
    errors: List[str] = []

    for p in paths:
        if not p.is_file():
            errors.append(f"{p}: file not found")
            continue
        errors.extend(check_links(p, anchor_cache))
        if args.privacy:
            errors.extend(check_privacy(p))

    if errors:
        for e in errors:
            print(e, file=sys.stderr)
        print(f"FAIL: {len(errors)} issue(s) found", file=sys.stderr)
        return 1

    print(f"PASS: checked {len(paths)} file(s)" + (" (links + privacy)" if args.privacy else " (links)"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
