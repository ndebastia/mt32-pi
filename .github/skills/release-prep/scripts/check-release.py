#!/usr/bin/env python3
"""Deterministic, read-only pre-release checks for pim-32.

Usage:
    python3 .github/skills/release-prep/scripts/check-release.py
    python3 .github/skills/release-prep/scripts/check-release.py --version 0.19.0

Without --version it reports the changelog's current shape and checks that the
documents agree with the submodule pins. With --version it additionally requires
the dated heading, the compare links and a version newer than the last tag.

Exit status: 0 when every check passes, 1 otherwise.
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
CHANGELOG = ROOT / "CHANGELOG.md"

# Submodule name -> version the documents quote for it.
PINNED = {
    "munt": "2.8.3",
    "fluidsynth": "2.6.1",
    "inih": "62",
    "circle-stdlib": "21",
}

# Version text that must stay present in the files that quote it.
DOCUMENTED = {
    "2.8.3": ("AGENTS.md", "docs/OPTIMIZATIONS.md", "CHANGELOG.md"),
    "2.6.1": ("AGENTS.md", "docs/OPTIMIZATIONS.md"),
    "r62": ("AGENTS.md", "docs/OPTIMIZATIONS.md"),
    "51.1.1": ("AGENTS.md", "docs/OPTIMIZATIONS.md"),
    "15.2.rel1": ("AGENTS.md", "docs/OPTIMIZATIONS.md", "BUILDING.md"),
}

UPSTREAM_FLOOR = (0, 13, 1)
PROJECT = "macroexp/mt32-pi"

failures: list[str] = []


def ok(message: str) -> None:
    print(f"  ok    {message}")


def fail(message: str) -> None:
    failures.append(message)
    print(f"  FAIL  {message}")


def git(*args: str) -> str:
    result = subprocess.run(("git", *args), cwd=ROOT, text=True, capture_output=True)
    if result.returncode != 0:
        return ""
    return result.stdout


def numeric(version: str) -> tuple[int, ...]:
    return tuple(int(part) for part in re.findall(r"\d+", version))


def normalise(tag: str, name: str) -> str:
    if name == "munt" and tag.startswith("munt_"):
        return tag[len("munt_") :].replace("_", ".")
    return tag.lstrip("v").lstrip("r")


def check_submodules() -> None:
    print("submodule pins (git submodule status)")
    pins: dict[str, str] = {}
    for line in git("submodule", "status").splitlines():
        match = re.match(r"\s*[+-]?[0-9a-f]+\s+(\S+)(?:\s+\((.*)\))?", line)
        if match:
            pins[Path(match.group(1)).name] = match.group(2) or ""

    if not pins:
        fail("no submodules reported - run `make submodules` first")
        return

    for name, expected in PINNED.items():
        tag = pins.get(name, "")
        if not tag:
            fail(f"{name}: no tag reported (detached HEAD or uninitialised submodule)")
            continue
        actual = normalise(tag, name)
        if actual != expected:
            fail(f"{name}: pinned at {tag} ({actual}) but the documents say {expected}")
        else:
            ok(f"{name}: {tag}")


def check_documented() -> None:
    print("documented versions")
    for version, files in DOCUMENTED.items():
        missing = []
        for file in files:
            path = ROOT / file
            if not path.exists():
                missing.append(f"{file} (missing)")
            elif version not in path.read_text(encoding="utf-8"):
                missing.append(file)
        if missing:
            fail(f"{version} is no longer mentioned in: {', '.join(missing)}")
        else:
            ok(f"{version}: {', '.join(files)}")


def changelog_text() -> str:
    if not CHANGELOG.exists():
        fail("CHANGELOG.md is missing")
        return ""
    return CHANGELOG.read_text(encoding="utf-8")


def check_changelog(version: str | None) -> None:
    print("CHANGELOG.md")
    text = changelog_text()
    if not text:
        return

    if not re.search(r"^## \[Unreleased\]$", text, re.M):
        fail("no `## [Unreleased]` heading")

    headings = re.findall(r"^## \[([^\]]+)\](?: - (\d{4}-\d{2}-\d{2}))?$", text, re.M)
    released = [(name, date) for name, date in headings if name != "Unreleased"]
    links = dict(re.findall(r"^\[([^\]]+)\]:\s*(\S+)$", text, re.M))

    if not released:
        fail("no released `## [X.Y.Z] - YYYY-MM-DD` heading")
        return

    newest, newest_date = released[0]
    ok(f"newest released heading: {newest} ({newest_date or 'no date'})")

    unreleased_link = links.get("unreleased", "")
    expected_unreleased = f"https://github.com/{PROJECT}/compare/v{newest}..HEAD"
    if unreleased_link == expected_unreleased:
        ok("[unreleased] link points at the newest release")
    else:
        fail(f"[unreleased] link is {unreleased_link or 'missing'}, expected {expected_unreleased}")

    if version is None:
        return

    match = next(((name, date) for name, date in released if name == version), None)
    if match is None:
        fail(f"no `## [{version}] - YYYY-MM-DD` heading yet")
    elif not match[1]:
        fail(f"`## [{version}]` has no date")
    else:
        ok(f"## [{version}] - {match[1]}")

    index = next((i for i, (name, _) in enumerate(released) if name == version), None)
    if index is not None:
        previous = released[index + 1][0] if index + 1 < len(released) else None
        if previous is None:
            expected = f"https://github.com/{PROJECT}/releases/tag/v{version}"
        else:
            expected = f"https://github.com/{PROJECT}/compare/v{previous}..v{version}"
        actual = links.get(version, "")
        if actual == expected:
            ok(f"[{version}] compare link")
        else:
            fail(f"[{version}] link is {actual or 'missing'}, expected {expected}")

    expected_unreleased = f"https://github.com/{PROJECT}/compare/v{version}..HEAD"
    if links.get("unreleased", "") == expected_unreleased:
        ok("[unreleased] link repointed at the new version")
    else:
        fail(f"[unreleased] link should be {expected_unreleased} once {version} is dated")


def check_ordering(version: str) -> None:
    print("version ordering")
    tags = [tag for tag in git("tag", "--list", "v*", "--sort=-v:refname").splitlines() if tag]
    candidate = numeric(version)

    if candidate <= UPSTREAM_FLOOR:
        fail(f"{version} does not sort above upstream's v0.13.1 - the updater would ignore it")
    else:
        ok(f"{version} sorts above upstream's v0.13.1")

    if not tags:
        fail("no existing v* tags to compare against")
        return

    newest = tags[0].lstrip("v")
    if candidate <= numeric(newest):
        fail(f"{version} is not newer than the last tag v{newest}")
    else:
        ok(f"{version} is newer than the last tag v{newest}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Read-only pre-release checks for pim-32.")
    parser.add_argument("--version", help="version being prepared, e.g. 0.19.0")
    args = parser.parse_args()

    if not (ROOT / "AGENTS.md").exists():
        print("run this from inside the pim-32 checkout", file=sys.stderr)
        return 2

    check_submodules()
    check_documented()
    check_changelog(args.version)
    if args.version:
        check_ordering(args.version)
    else:
        print("version ordering")
        print("  ok    skipped (pass --version to check the bump)")

    print()
    if failures:
        print(f"{len(failures)} check(s) failed")
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
