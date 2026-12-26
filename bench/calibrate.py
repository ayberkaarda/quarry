"""Measures the constants of the cost formulas and writes engine/opt/cost_constants.hpp.

just calibrate runs it. The constants are checked in, so a plan does not depend on the machine
that runs the query. Only their relations matter for a plan, and these are similar on all
machines. Each time is the median of several runs of one step, and each group of constants
is the solution of the measurements with the least relative errors.
"""

import json
import math
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests" / "oracle"))

from engine import binary  # noqa: E402

ROWS = 1_000_000
RUNS = 7
CACHED = 4096
TARGET = ROOT / "engine" / "opt" / "cost_constants.hpp"

DIGITS = "create table digits as " + " union all ".join(f"select {digit} as x" for digit in range(10))
NUMBER = "a.x + 10 * b.x + 100 * c.x + 1000 * d.x + 10000 * e.x + 100000 * f.x"
# `mixed` has the same numbers in an order that no cache can guess.
SETUP = f"""{DIGITS};
create table n as select n, mixed, n % 10 as few, n % 1000 as some, mixed * 0.5 as half,
    cast(mixed as varchar) || ' and some more text' as t
from (select {NUMBER} as n, cast(cast({NUMBER} as bigint) * 7919 % 1000003 as integer) as mixed
      from digits a, digits b, digits c, digits d, digits e, digits f) as q;
"""


def measure(file: Path, query: str, operation: str) -> tuple[float, dict]:
    """The nanoseconds of the first step with this name, and the step."""
    # Rules that move work into other steps are off.
    command = [binary(), file, "--threads", "1", "--without", "join-order"]
    statement = f"explain (analyze, format json) {query};\n"
    done = subprocess.run(command, input=statement * RUNS, capture_output=True, encoding="utf-8", check=True)
    steps = []
    for line in done.stdout.splitlines():
        steps.append(next(step for step in json.loads(line)["steps"] if step["operation"] == operation))
    times = [step["actual"]["milliseconds"] for step in steps]
    return statistics.median(times) * 1e6, steps[0]


def solve(rows: list[list[float]], times: list[float]) -> list[float]:
    """Constants of at least 0 with the least squares of the relative errors."""
    count = len(rows[0])
    weighted = [[value / time for value in row] for row, time in zip(rows, times, strict=True)]
    used = set(range(count))
    while True:
        order = sorted(used)
        matrix = [
            [sum(row[a] * row[b] for row in weighted) for b in order] + [sum(row[a] for row in weighted)]
            for a in order
        ]
        size = len(order)
        for pivot in range(size):
            best = max(range(pivot, size), key=lambda line: abs(matrix[line][pivot]))
            matrix[pivot], matrix[best] = matrix[best], matrix[pivot]
            for line in range(size):
                if line != pivot:
                    factor = matrix[line][pivot] / matrix[pivot][pivot]
                    matrix[line] = [a - factor * b for a, b in zip(matrix[line], matrix[pivot], strict=True)]
        found = {name: matrix[index][size] / matrix[index][index] for index, name in enumerate(order)}
        negative = [name for name, value in found.items() if value < 0]
        if not negative:
            return [found.get(name, 0.0) for name in range(count)]
        used.remove(min(negative, key=lambda name: found[name]))


def report(name: str, rows: list[list[float]], times: list[float], constants: list[float]) -> None:
    factors = [
        sum(value * constant for value, constant in zip(row, constants, strict=True)) / time
        for row, time in zip(rows, times, strict=True)
    ]
    print(f"{name}: predicted / measured from {min(factors):.2f} to {max(factors):.2f}")


def expressions(file: Path) -> dict[str, float]:
    def cost(first: str, second: str, operations: int) -> float:
        times = [measure(file, f"select {text} as x from n", "project")[0] for text in (first, second)]
        return max((times[1] - times[0]) / operations / ROWS, 0.1)

    number = [
        cost("half + 1.5", "half + 1.5 + half + 2.5 + half + 3.5", 4),
        cost("cast(n as double) * 2", "cast(n as double) * 2 * cast(mixed as double) * 3", 3),
        cost("n < 5", "n < 5 or mixed > 7 or some < 3", 4),
    ]
    text = [
        cost("n < 5", "t like '%99%'", 1),
        cost("n < 5", "t = '17 and some more text'", 1),
        cost("n < 5", "substring(t, 1, 3)", 1),
    ]
    return {"operation": statistics.mean(number), "text_operation": statistics.mean(text)}


def scans(file: Path) -> dict[str, float]:
    number, _ = measure(file, "select count(n + mixed + some + few) from n", "scan")
    text, _ = measure(file, "select count(t) from n", "scan")
    return {"stored_number": number / 4 / ROWS, "stored_text": text / ROWS}


def joins(file: Path) -> dict[str, float]:
    names = ["build_row", "probe_row", "key", "cache", "pair", "copy_number", "copy_text"]
    rows, times = [], []

    def add(
        query: str, keys: int, pairs: float, columns=(0, 0), texts=(0, 0), operation="inner join"
    ) -> None:
        """`columns` and `texts` are how many the hash table has and how many come out."""
        time, step = measure(file, query, operation)
        probe, build = step["actual"]["inputRows"]
        output = step["actual"]["rows"]
        looks = max(0.0, math.log2(build / CACHED)) if keys else 0
        rows.append(
            [build, probe, keys * (build + probe), looks * (build + probe), pairs]
            + [build * columns[0] + output * columns[1], build * texts[0] + output * texts[1]]
        )
        times.append(time)

    for size in (100, 1000, 10_000, 100_000, 1_000_000):
        right = f"(select mixed as k, half, some, few, t from n where n < {size}) as r"
        add(f"select count(*) from n join {right} on mixed = k", 1, size, (1, 0))
        add(
            f"select count(*) from n where mixed in (select mixed from n as r where n < {size})",
            1,
            0,
            (1, 0),
            operation="semi join",
        )
        add(f"select count(*) from n join {right} on mixed = k and n.some = r.some", 2, size, (2, 0))
        add(
            f"select sum(r.half), sum(r.some), sum(r.few), sum(n) from n join {right} on mixed = k",
            1,
            size,
            (4, 4),
        )
        add(f"select max(r.t) from n join {right} on mixed = k", 1, size, (1, 0), (1, 1))
        # Only a small left side: what is left is the hash table.
        small = "(select mixed, some from n where n < 100) as l"
        add(f"select count(*) from {small} join {right} on mixed = k", 1, min(size, 100), (1, 0))
    for each in (10, 100):
        right = f"(select some as k from n where n < {each * 1000}) as r"
        left = "(select some, n from n where n < 50000) as l"
        add(f"select count(*) from {left} join {right} on some = k", 1, 50_000 * each, (1, 0))
        add(f"select sum(l.n) from {left} join {right} on some = k", 1, 50_000 * each, (1, 1))
    constants = solve(rows, times)
    report("joins", rows, times, constants)
    return dict(zip(names, constants, strict=True))


def groups(file: Path, known: dict[str, float]) -> dict[str, float]:
    names = ["group_row", "group", "call"]
    rows, times = [], []
    calls = ["count(*)", "sum(some)", "min(half)", "avg(few)"]
    for key, count in (
        ("few", 10),
        ("some", 1000),
        ("n / 100", 10_000),
        ("mixed % 100000", 100_000),
        ("mixed", ROWS),
    ):
        group = f"cast({key} as integer)" if "/" in key else key
        for number in (1, 4):
            source = f"(select {group} as k, some, half, few from n) as q"
            query = f"select k, {', '.join(calls[:number])} from {source} group by k"
            time, _ = measure(file, query, "aggregate")
            rows.append([ROWS, count, ROWS * number])
            times.append(max(time - ROWS * known["key"], time / 10))
    constants = solve(rows, times)
    report("groups", rows, times, constants)
    return dict(zip(names, constants, strict=True))


def sorts(file: Path, known: dict[str, float]) -> dict[str, float]:
    found = []
    for size in (10_000, 100_000, 1_000_000):
        time, _ = measure(file, f"select mixed, half from n where n < {size} order by mixed", "sort")
        found.append((time - 2 * size * known["copy_number"]) / (size * math.log2(size)))
    return {"compare": statistics.mean(found)}


COMMENTS = {
    "stored_number": "reading a value from a file",
    "stored_text": "the same for a text",
    "operation": "one operator for one row",
    "text_operation": "one that has a text on one of its sides",
    "copy_number": "one value of a row that a step keeps or gives",
    "copy_text": "the same for a text",
    "build_row": "one row of the right side of a join",
    "probe_row": "one row of the left side",
    "key": "one key of a row on either side",
    "cache": "for each doubling of the right side above `cached_rows`",
    "pair": "two rows with the same keys",
    "group_row": "one row of an aggregation",
    "group": "one group",
    "call": "one aggregate function for one row",
    "compare": "two rows of a sort",
}


def main() -> None:
    with tempfile.TemporaryDirectory() as folder:
        file = Path(folder) / "numbers.qry"
        subprocess.run([binary(), file], input=SETUP, encoding="utf-8", check=True, stdout=subprocess.DEVNULL)
        found = expressions(file) | scans(file) | joins(file)
        found |= groups(file, found)
        found |= sorts(file, found)
    lines = [
        "#pragma once",
        "",
        "/// Nanoseconds. Written by bench/calibrate.py, which explains how they are measured.",
        "namespace quarry::opt::constants {",
        "",
    ]
    code = {name: f"inline constexpr double {name} = {max(found[name], 0.01):.2f};" for name in COMMENTS}
    width = max(map(len, code.values()))
    lines += [f"{code[name]:<{width}} // {comment}" for name, comment in COMMENTS.items()]
    lines += [
        "",
        "/// A hash table with fewer rows is as fast as a tiny one.",
        f"inline constexpr double cached_rows = {CACHED};",
        "",
        "} // namespace quarry::opt::constants",
    ]
    TARGET.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print(TARGET.relative_to(ROOT).as_posix())


if __name__ == "__main__":
    main()
