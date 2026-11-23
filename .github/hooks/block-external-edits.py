#!/usr/bin/env python3
"""PreToolUse hook: refuse writes inside external/ submodules.

`external/` holds third-party trees. A change there belongs in a submodule
pointer bump or in a patch under patches/, never in an in-place edit.
Reads and searches are untouched - only tools whose name looks like a write.

Reads the hook payload (JSON) on stdin, writes a permission decision on stdout.
Fails open: anything unexpected exits 0 without a decision.
"""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WRITE_TOOL = re.compile(r"(edit|write|create|insert|replace|delete|rename|patch|upload)", re.I)
PATH_KEYS = {
    "file_path",
    "filePath",
    "path",
    "uri",
    "target",
    "destination",
    "new_path",
    "newPath",
    "notebook_path",
    "notebookPath",
}


def tool_name(payload: dict) -> str:
    for key in ("tool_name", "toolName", "tool", "name"):
        value = payload.get(key)
        if isinstance(value, str):
            return value
    return ""


def path_values(value: object):
    if isinstance(value, dict):
        for key, item in value.items():
            if key in PATH_KEYS and isinstance(item, str):
                yield item
            else:
                yield from path_values(item)
    elif isinstance(value, list):
        for item in value:
            yield from path_values(item)


def as_path(text: str) -> Path:
    if text.startswith("file://"):
        text = text[len("file://") :]
    candidate = Path(text)
    return candidate.resolve() if candidate.is_absolute() else (ROOT / candidate).resolve()


def main() -> int:
    try:
        payload = json.load(sys.stdin)
    except (json.JSONDecodeError, OSError, UnicodeDecodeError):
        return 0
    if not isinstance(payload, dict) or not WRITE_TOOL.search(tool_name(payload)):
        return 0

    tool_input = payload.get("tool_input") or payload.get("toolInput") or payload
    for text in path_values(tool_input):
        try:
            relative = as_path(text).relative_to(ROOT)
        except (OSError, ValueError):
            continue
        if relative.parts and relative.parts[0] == "external":
            print(
                json.dumps(
                    {
                        "hookSpecificOutput": {
                            "hookEventName": "PreToolUse",
                            "permissionDecision": "deny",
                            "permissionDecisionReason": (
                                f"{relative.as_posix()} is inside a submodule. Bump the submodule pointer, "
                                "or add a patch under patches/ named after the submodule version "
                                "(see AGENTS.md, 'Never edit external/ in place')."
                            ),
                        }
                    }
                )
            )
            return 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
