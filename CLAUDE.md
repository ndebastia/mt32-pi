# CLAUDE.md

The shared agent instructions for this repository are in [AGENTS.md](AGENTS.md). Read that first — build commands,
the note-timing rule, conventions, git workflow and traps all live there. This file only records what is specific
to Claude Code sessions.

- **The punchlist is the handoff.** Start every session in its "Current state / handoff" section
  (https://claude.ai/artifact/QZmVguavkG1sY6nDBfaEXs), and update it before you finish: what is released, what is
  open, what to do next. Tick or add items as work completes or new tasks turn up.
- **GraphQL is blocked.** Create and merge pull requests with the REST API
  (`gh api repos/macroexp/mt32-pi/pulls ...`, `gh api -X PUT .../pulls/N/merge`); `gh pr create` fails. The
  Actions API is blocked too — read CI status from
  `gh api repos/macroexp/mt32-pi/commits/<sha>/check-runs`.
- **Sessions cannot push tags or publish releases.** Date the version in `CHANGELOG.md` in its own pull request;
  the maintainer publishes the tag and release from `main`.
- **Commit trailers used by this project's AI commits:** `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`
  and `Claude-Session: https://claude.ai/code/session_...`.
