---
description: "Lint pins, changelog shape, release and version-pin discipline for scripts/, docs/ and CHANGELOG.md in mt32-pi."
applyTo: "scripts/**,docs/**,CHANGELOG.md"
---

# Scripts, docs and the changelog

## Lint is pinned, and black has no config file

CI runs, over everything under `scripts/` recursively:

- **black `26.10.1`** with `--check --diff --preview`. There is no `pyproject.toml`; the style *is* that version with
  `--preview`. Formatting with a different black will produce a diff CI rejects.
- **isort** with `profile = black` (`.isort.cfg`) and **flake8** with `max-line-length = 88`, `extend-ignore = E203`
  (`.flake8`).
- **shellcheck** over `scripts/` (`ludeeus/action-shellcheck@2.0.0`).

Run them locally before pushing; do not reformat files you did not otherwise touch. `.editorconfig` says
4 spaces for `*.py`, tabs elsewhere.

## The updater is a compatibility surface

`scripts/mt32pi_updater.py` runs on users' machines (Windows and Linux) against a device that still identifies
itself as **`mt32-pi`** in its boot log and FTP banner. Keep the script stdlib-only and path-portable, and treat
these as contracts:

- the banner/version string used to compare releases, and the rule that tags must sort above upstream's `v0.13.1`;
- the FTP virtual file names, above all `mt32pi-status.txt`. `scripts/dev/power-log.py` carries a `FIELDS` list that
  mirrors it — update both together;
- the `STOR` upload path used to push a kernel to a card.

`mt32pi_installer.sh` is interactive and must stay safe on a fresh card: no destructive operation without an
explicit confirmation, and no silent overwrite of bootloader files.

## CHANGELOG.md

Keep a Changelog + SemVer. `## [Unreleased]` comes first with `### Added` / `### Changed` / `### Fixed`
(`### Removed` when used); released sections are `## [X.Y.Z] - YYYY-MM-DD`, newest first.

- One bullet per user-visible change, written as **symptom → cause → fix**, in prose. Users read this to decide
  whether to update; "refactor X" is not an entry.
- Add the matching `[X.Y.Z]` compare-link definition at the bottom of the file in the same edit as the heading.
- Dating a release happens in its own PR (`## [Unreleased]` → `## [X.Y.Z] - YYYY-MM-DD`); the maintainer then tags.
  Do not tag, and do not invent a version number.

## Docs describe measurements, not expectations

- State what was measured and on which hardware; mark anything unverified as unverified (the amplitude of the
  left-justified I2S link is the current example). Never present a guess as the fix for a hardware symptom.
- Version pins must agree across `AGENTS.md`, `docs/OPTIMIZATIONS.md`, `CHANGELOG.md` and the submodule pointers.
  Verify with `git submodule status` — not with version macros inside the submodule, which can disagree with the tag.
- `docs/OPTIMIZATIONS.md` is the fork's authoritative list of deviations and real-time limits; extend it rather than
  starting a new document.
- `docs/MISTER-PROTOCOL.md` is a change map with `file:line` references — update those lines when the code moves,
  and keep proposed extensions labelled as proposals.
- `docs/SD-CARD-3A-MISTER.md` is a runbook for one specific card (drive letters, 400 kHz). Treat it as a template;
  it does not override the measured 100 kHz in `AGENTS.md`.
