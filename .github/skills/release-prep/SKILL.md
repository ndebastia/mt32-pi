---
name: release-prep
description: "Prepare and verify a pim-32 release: check submodule pins against the documented versions, date CHANGELOG.md correctly, confirm the tag ordering the updater needs, and check CI before handing over. Use when asked to cut a release, prepare the version bump, verify the changelog before tagging, or check that docs and submodules agree."
argument-hint: "Version to prepare, e.g. 0.19.0"
---

# Release preparation

Releases are the maintainer's. A session prepares and verifies; it never creates the tag or the GitHub release
(see [AGENTS.md](../../../AGENTS.md) and `CLAUDE.md`).

## When to use

- "Cut 0.19.0", "date the changelog", "prepare the release PR".
- "Is the repo consistent before tagging?"
- After a dependency bump, to confirm the pins did not drift from what the docs claim.

## Procedure

1. **Pick the version.** Next SemVer above the newest tag (`git tag --list 'v*' --sort=-v:refname | head -1`).
   It must sort above upstream's `v0.13.1`, because the updater parses the `mt32-pi` banner and compares versions.
   Ask the maintainer if the bump is not obvious; do not invent a number.

2. **Run the checks.** From the repository root:

   ```sh
   python3 .github/skills/release-prep/scripts/check-release.py --version X.Y.Z
   ```

   It verifies, read-only:
   - every submodule tag from `git submodule status` matches the version the docs quote;
   - the documented versions (Munt, FluidSynth, inih, Circle, toolchain) still appear in `AGENTS.md`,
     `docs/OPTIMIZATIONS.md`, `BUILDING.md` and `CHANGELOG.md`;
   - `## [X.Y.Z] - YYYY-MM-DD` exists with a real date, plus its compare-link definition and a `[unreleased]`
     link that points at `vX.Y.Z..HEAD`;
   - the version is newer than the newest tag and above the upstream floor.

3. **Date the changelog** in its own PR:
   - rename `## [Unreleased]` to `## [X.Y.Z] - YYYY-MM-DD` and start a fresh empty `## [Unreleased]` above it;
   - add `[X.Y.Z]: https://github.com/macroexp/mt32-pi/compare/vPREVIOUS..vX.Y.Z` in version order at the bottom;
   - repoint `[unreleased]` to `.../compare/vX.Y.Z..HEAD`;
   - make sure every user-visible change in the section reads as symptom → cause → fix.

4. **Confirm CI is green on the PR and on `main`:**

   ```sh
   gh api repos/macroexp/mt32-pi/commits/<sha>/check-runs \
     --jq '.check_runs[] | [.name, .conclusion] | @tsv'
   ```

   `lint`, `build` (all six boards), `host-tests` (TSan and ASan/UBSan), `thread-safety` and `package` must all
   be green.

5. **Sanity-build locally when a toolchain is present:** the two host-test configurations from
   [AGENTS.md](../../../AGENTS.md), and `make -j"$(nproc)" BOARD=pi3-64` plus `BOARD=pi5-64`. Run `make mrproper`
   before switching boards.

6. **Hand over.** Report the version, the check output, the PR link and anything still open. The maintainer tags
   `vX.Y.Z` and publishes the release; CI then attaches `pim-32-X.Y.Z.zip` and a `SHA256SUMS`.

## Failure handling

- A submodule tag that disagrees with the docs is a **real finding**: the pin or the documentation is wrong, and a
  release built now would ship a version nobody validated with the docs claiming otherwise. Fix the discrepancy in
  its own commit before dating the version.
- The submodule tag is the source of truth, not version macros inside the submodule tree (the `munt_2_8_3` tag's own
  CMake says 2.8.4). Do not "fix" the docs to match a macro.
- If `check-release.py` reports a missing link definition, add it; do not delete the check.
