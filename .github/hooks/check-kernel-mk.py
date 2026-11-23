#!/usr/bin/env python3
"""PostToolUse hook: warn when a src/**.cpp file is not listed in Kernel.mk.

`Kernel.mk` names every object explicitly. A new translation unit that is never
added to OBJS compiles fine and is silently left out of the kernel, which is how
features "work" in the host tests and vanish on the Pi.

Reads the hook payload (JSON) on stdin and prints a system message when needed.
Never blocks; incompatible payloads exit 0 silently.
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KERNEL_MK = ROOT / "Kernel.mk"
PATH_KEYS = {
    "file_path",
    "filePath",
    "path",
    "uri",
    "target",
    "destination",
    "new_path",
    "newPath",
}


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
    if not isinstance(payload, dict) or not KERNEL_MK.exists():
        return 0

    listing = KERNEL_MK.read_text(encoding="utf-8", errors="replace")
    tool_input = payload.get("tool_input") or payload.get("toolInput") or payload

    missing: list[str] = []
    for text in path_values(tool_input):
        try:
            relative = as_path(text).relative_to(ROOT)
        except (OSError, ValueError):
            continue
        if relative.suffix != ".cpp" or not relative.parts or relative.parts[0] != "src":
            continue
        if relative.with_suffix(".o").as_posix() not in listing:
            missing.append(relative.as_posix())

    if not missing:
        return 0

    names = ", ".join(f"{path} ({path[:-4]}.o)" for path in dict.fromkeys(missing))
    print(
        json.dumps(
            {
                "systemMessage": (
                    f"Kernel.mk does not list {names}. Without an entry in OBJS the file compiles but is never "
                    "linked into the kernel; add it to Kernel.mk before building."
                )
            }
        )
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
