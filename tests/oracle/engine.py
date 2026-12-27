"""Runs SQL in the command line of the engine and in DuckDB, and compares the results."""

import json
import math
import os
import re
import subprocess
import sys
from collections.abc import Iterable
from decimal import Decimal
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

# Relative difference that is allowed for DOUBLE. The order of a sum changes its last digits.
TOLERANCE = 1e-12

# Where the types differ by design. The engine has no whole number above 64 bits,
# and no type for a column that is only NULL. See docs/sql/README.md.
TYPES = {"HUGEINT": "DECIMAL(38,0)", '"NULL"': "INTEGER"}


def binary() -> Path:
    preset, name = ("windows", "quarry.exe") if sys.platform == "win32" else ("linux", "quarry")
    path = Path(os.environ.get("QUARRY_BUILD", ROOT / "build")) / preset / "cli" / name
    if not path.exists():
        raise FileNotFoundError(f"{path} is missing, run `just engine` first")
    return path


QUERIES = Path(__file__).resolve().parents[1] / "fuzz" / "corpus" / "sql"
TPCH_QUERIES = [f"q{number:02}" for number in range(1, 23)]
# All rules of the planner.
RULES = ["fold-constants", "common-conditions", "move-conditions", "prune-columns", "join-order", "top-rows"]


def run(
    statements: str,
    vector_size: int = 2048,
    without: Iterable[str] = (),
    file: Path | None = None,
    statistics: str = "real",
    orders: Iterable[str] = (),
    threads: int | None = None,
    morsel_rows: int | None = None,
    memory: str | None = None,
    worker_memory: int | None = None,
) -> list[dict]:
    """Every statement gives one dictionary. `without` are rules of the planner to leave out.

    `statistics` are the real ones, none or wrong ones. `orders` are for the joins, as
    EXPLAIN (ORDERS) lists them. Without `threads` there are as many as the processor has.
    `morsel_rows` is how many rows one takes at once, and `memory` a limit as in 200KB, which
    allows a thread for every `worker_memory` bytes of a step.
    """
    command = [binary(), "--format", "json", "--vector-size", str(vector_size), "--statistics", statistics]
    if file:
        command.append(file)
    for rule in without:
        command += ["--without", rule]
    for order in orders:
        command += ["--order", order]
    numbers = {
        "--threads": threads,
        "--morsel-rows": morsel_rows,
        "--memory": memory,
        "--worker-memory": worker_memory,
    }
    for option, value in numbers.items():
        if value is not None:
            command += [option, str(value)]
    done = subprocess.run(command, input=statements, capture_output=True, encoding="utf-8", timeout=100)
    if done.returncode != 0:
        raise RuntimeError(done.stderr)
    decoder = json.JSONDecoder(parse_float=Decimal)
    text = done.stdout.strip()
    results = []
    while text:
        result, end = decoder.raw_decode(text)
        results.append(result)
        text = text[end:].lstrip()
    return results


def expected_type(duckdb_type: str) -> str:
    return TYPES.get(duckdb_type, duckdb_type)


def as_expected(value, type_name: str):
    """A value of DuckDB as `as_actual` gives it."""
    if value is None or type_name in ("INTEGER", "BIGINT", "BOOLEAN", "VARCHAR", "DOUBLE"):
        return value
    if type_name == "TIMESTAMP" and "." in str(value):
        return str(value).rstrip("0")
    return Decimal(value) if type_name.startswith("DECIMAL") else str(value)


def as_actual(value, type_name: str):
    """A value of the JSON output. Python writes no date, so dates stay texts."""
    if value is None:
        return None
    if type_name == "DOUBLE":
        return float(value)  # nan and inf are texts in JSON
    return Decimal(value) if type_name.startswith("DECIMAL") else value


def same(actual, expected) -> bool:
    if isinstance(actual, float) and isinstance(expected, float):
        return math.isclose(actual, expected, rel_tol=TOLERANCE) or (
            math.isnan(actual) and math.isnan(expected)
        )
    return type(actual) is type(expected) and actual == expected


def sort_key(row: list) -> list[str]:
    # First without the last digits, which may differ.
    row = [value + 0.0 if isinstance(value, float) else value for value in row]  # -0.0 is 0.0
    rounded = [f"{value:.6e}" if isinstance(value, float) else str(value) for value in row]
    return rounded + [str(value) for value in row]


def without_subqueries(query: str) -> str:
    """The query without everything in parentheses. The order of a subquery says nothing about the result."""
    while True:
        shorter = re.sub(r"\([^()]*\)", "", query)
        if shorter == query:
            return query
        query = shorter


def is_ordered(query: str) -> bool:
    return "order by" in without_subqueries(query.lower())


def sorted_rows(result: dict) -> dict:
    return result | {"rows": sorted(result["rows"], key=sort_key)}


def compare(result: dict, connection, query: str) -> None:
    cursor = connection.execute(query)
    types = [expected_type(str(column[1])) for column in cursor.description]
    expected = [
        [as_expected(value, type_name) for value, type_name in zip(row, types, strict=True)]
        for row in cursor.fetchall()
    ]
    names = [column["type"] for column in result["columns"]]
    assert names == types, f"types {names} instead of {types}"
    actual = [
        [as_actual(value, type_name) for value, type_name in zip(row, types, strict=True)]
        for row in result["rows"]
    ]
    assert len(actual) == len(expected), f"{len(actual)} rows instead of {len(expected)}"
    if not is_ordered(query):
        # Without ORDER BY the order of rows says nothing.
        actual, expected = (sorted(rows, key=sort_key) for rows in (actual, expected))
    for number, (left, right) in enumerate(zip(actual, expected, strict=True)):
        assert all(map(same, left, right)), f"row {number}: {left} instead of {right}"
