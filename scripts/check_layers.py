"""Fails if a part of the engine includes a part above it."""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# A part may include itself and the parts named here.
LAYERS = {
    "common": set(),
    "sql": {"common"},
    "storage": {"common"},
    "bind": {"common", "sql", "storage"},
    "opt": {"common", "storage", "bind"},
    "exec": {"common", "storage", "bind", "opt"},
    "api": {"common", "sql", "storage", "bind", "opt", "exec"},
}
INCLUDE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.MULTILINE)


def problems():
    for file in sorted((ROOT / "engine").rglob("*.[ch]pp")):
        name = file.relative_to(ROOT).as_posix()
        part = file.relative_to(ROOT / "engine").parts[0]
        if part not in LAYERS:
            yield f"{name}: {part} is no known part of the engine"
            continue
        for target in INCLUDE.findall(file.read_text(encoding="utf-8")):
            if target.startswith("quarry/"):
                continue
            pieces = target.split("/")
            if pieces[0] != "engine" or not (ROOT / target).exists():
                yield f'{name}: "{target}" has to be a path from the root of the repository'
            elif pieces[1] != part and pieces[1] not in LAYERS[part]:
                yield f"{name}: {part} may not include {pieces[1]}"


if found := list(problems()):
    sys.exit("\n".join(found))
print("the include graph points downwards")
