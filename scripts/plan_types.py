"""Writes the TypeScript types for schema/plan.schema.json.

python scripts/plan_types.py          writes studio/src/plan/types.ts
python scripts/plan_types.py --check  fails if the file is not up to date
"""

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCHEMA = ROOT / "schema" / "plan.schema.json"
TARGET = ROOT / "studio" / "src" / "plan" / "types.ts"
SIMPLE = {"string": "string", "boolean": "boolean", "number": "number", "integer": "number", "null": "null"}


def type_of(schema: dict) -> str:
    """Only what the schema uses. Anything else has to fail here and not in the studio."""
    if "$ref" in schema:
        return schema["$ref"].removeprefix("#/$defs/")
    if "const" in schema:
        return json.dumps(schema["const"])
    if "enum" in schema:
        return " | ".join(json.dumps(value) for value in schema["enum"])
    if "anyOf" in schema:
        return " | ".join(type_of(part) for part in schema["anyOf"])
    if schema["type"] == "array":
        items = type_of(schema["items"])
        return f"({items})[]" if " " in items else f"{items}[]"
    return SIMPLE[schema["type"]]


def declaration(name: str, schema: dict) -> str:
    lines = [f"/** {schema['description']} */"]
    if schema.get("type") != "object":
        return "\n".join([*lines, f"export type {name} = {type_of(schema)};"])
    if set(schema["required"]) != set(schema["properties"]) or schema["additionalProperties"]:
        raise ValueError(f"{name} has optional or unknown properties")
    lines.append(f"export interface {name} {{")
    for key, value in schema["properties"].items():
        if "description" in value:
            lines.append(f"  /** {value['description']} */")
        lines.append(f"  {key}: {type_of(value)};")
    return "\n".join([*lines, "}"])


def types() -> str:
    schema = json.loads(SCHEMA.read_text(encoding="utf-8"))
    version = schema["properties"]["version"]["const"]
    parts = [
        "// Made from schema/plan.schema.json by scripts/plan_types.py. Change the schema and not this file.",
        f"export const PLAN_VERSION = {version};",
        declaration(schema["title"], schema),
        *(declaration(name, part) for name, part in schema["$defs"].items()),
    ]
    return "\n\n".join(parts) + "\n"


def main() -> int:
    if "--check" not in sys.argv:
        TARGET.parent.mkdir(parents=True, exist_ok=True)
        TARGET.write_text(types(), encoding="utf-8", newline="\n")
        print(TARGET.relative_to(ROOT).as_posix())
        return 0
    if TARGET.is_file() and TARGET.read_text(encoding="utf-8") == types():
        return 0
    print(f"{TARGET.relative_to(ROOT).as_posix()} is not up to date. Run `just types`.", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
