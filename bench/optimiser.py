"""Measures what the order of the joins is worth, and how good the estimates are.

just bench-optimiser [SCALE...] writes docs/benchmarks/optimiser.md. "Before" is the plan with
the joins as the query has them. All other rules are on in both.
"""

import json
import math
import platform
import statistics
import subprocess
import sys
import tempfile
from collections import defaultdict
from datetime import date
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests" / "oracle"))

from storage import memory, number, processor, table_of, text  # noqa: E402

from engine import QUERIES, TPCH_QUERIES, binary, run  # noqa: E402
from plans import setup  # noqa: E402

RUNS = 7
BEFORE = ("--without", "join-order")
# Both plans are the same up to here, or the clock is not better.
EQUAL = 0.05


def documents(file: Path, statement: str, *options: str) -> list[dict]:
    done = subprocess.run(
        [binary(), file, "--threads", "1", *options],
        input=statement,
        capture_output=True,
        encoding="utf-8",
        check=True,
    )
    return [json.loads(line) for line in done.stdout.splitlines()]


def children(steps: list[dict]) -> dict[int, list[dict]]:
    below = defaultdict(list)
    for step in steps:
        below[step["parent"]].append(step)
    return below


def levels(document: dict) -> list[tuple[int, dict]]:
    """Every join with the number of joins on the longest way below it, and itself."""
    below = children(document["steps"])
    height: dict[int, int] = {}
    found = []
    for step in reversed(document["steps"]):
        height[step["id"]] = max((height[child["id"]] for child in below[step["id"]]), default=0)
        if step["operation"].endswith("join"):
            height[step["id"]] += 1
            found.append((height[step["id"]], step))
    return found


class Side:
    """The runs of a query with one of the two plans."""

    def __init__(self) -> None:
        self.times: list[float] = []
        self.planning: list[float] = []
        self.document: dict = {}

    def add(self, document: dict) -> None:
        self.document = document
        self.times.append(document["measured"]["milliseconds"])
        self.planning.append(document["decisions"]["milliseconds"])

    @property
    def time(self) -> float:
        return statistics.median(self.times)

    @property
    def flow(self) -> int:
        return sum(step["actual"]["rows"] for _, step in levels(self.document))

    @property
    def q_errors(self) -> list[float]:
        return [step["qError"] for _, step in levels(self.document)]

    def spread(self) -> str:
        return f"{self.time:.1f} ({min(self.times):.1f} to {max(self.times):.1f})"


def measure(file: Path) -> dict[str, tuple[Side, Side]]:
    result = {}
    for query in TPCH_QUERIES:
        statement = (
            f"explain (analyze, format json) {(QUERIES / f'{query}.sql').read_text(encoding='utf-8')}\n"
        )
        sides = Side(), Side()
        # The first run of each process warms the cache. The plans take turns, so a slow moment hits both.
        for _ in range(RUNS):
            for side, options in zip(sides, (BEFORE, ()), strict=True):
                side.add(documents(file, statement * 2, *options)[1])
        result[query] = sides
        print(query, sides[0].spread(), sides[1].spread(), flush=True)
    return result


def times_table(result: dict[str, tuple[Side, Side]]) -> str:
    rows = []
    for query, (before, after) in result.items():
        rows.append(
            [
                query.upper().replace("Q0", "Q"),
                before.spread(),
                after.spread(),
                f"{after.time / before.time:.2f}",
            ]
            + [f"{statistics.median(after.planning):.2f}", number(before.flow), number(after.flow)]
            + [f"{max(after.q_errors):.1f}" if after.q_errors else "-"]
        )
    before, after = (sum(sides[side].time for sides in result.values()) for side in (0, 1))
    mean = math.exp(statistics.mean(math.log(a.time / b.time) for b, a in result.values()))
    planning = sum(statistics.median(after.planning) for _, after in result.values())
    flows = [number(sum(sides[side].flow for sides in result.values())) for side in (0, 1)]
    rows.append(
        ["**all**", f"{before:.1f}", f"{after:.1f}", f"{after / before:.2f}", f"{planning:.2f}", *flows, ""]
    )
    head = ["", "before, ms", "after, ms", "after / before", "optimiser, ms"]
    head += ["rows out of joins, before", "after", "largest q-error"]
    return f"{table_of(head, rows, {0})}\n\nGeometric mean of after / before: {mean:.2f}."


def is_same(before: Side, after: Side) -> bool:
    plans = [[(step["depth"], step["text"]) for step in side.document["steps"]] for side in (before, after)]
    return plans[0] == plans[1]


def summary(result: dict[str, tuple[Side, Side]]) -> str:
    same = [query for query, sides in result.items() if is_same(*sides)]

    def names(chosen) -> str:
        found = [
            f"{query.upper().replace('Q0', 'Q')} ({after.time / before.time:.2f})"
            for query, (before, after) in result.items()
            if query not in same and chosen(after.time / before.time)
        ]
        return ", ".join(found) or "none"

    slower = names(lambda factor: factor > 1 + EQUAL)
    faster = names(lambda factor: factor < 1 - EQUAL)
    more = [
        query.upper().replace("Q0", "Q")
        for query, (before, after) in result.items()
        if after.flow > before.flow
    ]
    noise = [abs(result[query][1].time / result[query][0].time - 1) for query in same]
    return "\n".join(
        [
            text(
                "- The same plan in both, so any difference is noise",
                f"(here up to {100 * max(noise, default=0):.0f} %):",
                f"{', '.join(query.upper().replace('Q0', 'Q') for query in same) or 'none'}.",
            ),
            text(f"- Slower by more than {EQUAL * 100:.0f} %: {slower}."),
            text(f"- Faster by more than {EQUAL * 100:.0f} %: {faster}."),
            text(f"- More rows out of joins than before: {', '.join(more) or 'none'}."),
        ]
    )


def level_table(result: dict[str, tuple[Side, Side]]) -> str:
    by_level: dict[int, list[float]] = defaultdict(list)
    for _, after in result.values():
        for level, step in levels(after.document):
            by_level[level].append(step["qError"])
    rows = [
        [str(level), str(len(errors)), f"{statistics.median(errors):.2f}"]
        + [f"{sorted(errors)[math.ceil(0.9 * len(errors)) - 1]:.1f}", f"{max(errors):.1f}"]
        for level, errors in sorted(by_level.items())
    ]
    return table_of(["level", "joins", "median", "90 % are below", "largest"], rows, set())


def shapes(folder: Path) -> str:
    """The time of the optimiser alone for many tables."""
    file = folder / "shapes.qry"
    numbers = " union all ".join(f"select {value} as x" for value in range(10))
    setup = f"create table numbers as {numbers};\n"
    setup += "create table t as select a.x + 10 * b.x as a, a.x as b, b.x as c from numbers a, numbers b;\n"
    run(setup, file=file)
    links = {
        "chain": lambda a, b: b == a + 1,
        "star": lambda a, b: a == 0,
        "clique": lambda a, b: True,
    }
    rows = []
    for shape, linked in links.items():
        for count in (4, 8, 12, 13):
            pairs = [(a, b) for a in range(count) for b in range(a + 1, count) if linked(a, b)]
            query = f"select count(*) from {', '.join(f't as t{table}' for table in range(count))} where "
            query += " and ".join(f"t{a}.a = t{b}.a" for a, b in pairs)
            found = documents(file, f"explain (format json) {query};\n" * RUNS)
            times = [document["decisions"]["milliseconds"] for document in found]
            joins = found[0]["decisions"]["joins"][0]
            rows.append([shape, str(count), joins["algorithm"], f"{joins['considered']:,}"])
            rows[-1].append(f"{statistics.median(times):.2f}")
    return table_of(["shape", "tables", "algorithm", "orders", "optimiser, ms"], rows, {0, 2})


def section(scale: str, folder: Path) -> str:
    file = folder / f"tpch-{scale}.qry"
    # Without the time limit of the tests.
    subprocess.run(
        [binary(), file], input=setup(scale), encoding="utf-8", check=True, stdout=subprocess.DEVNULL
    )
    result = measure(file)
    file.unlink()
    parts = [f"## Scale {scale}", summary(result), times_table(result)]
    parts += [f"### Q-error of the joins at scale {scale}", level_table(result)]
    return "\n\n".join(parts)


def main(scales: list[str]) -> None:
    with tempfile.TemporaryDirectory() as temporary:
        folder = Path(temporary)
        sections = [section(scale, folder) for scale in scales]
        optimising = shapes(folder)
    version = subprocess.run(
        [binary(), "--version"], capture_output=True, text=True, check=True
    ).stdout.strip()
    system = f"{platform.system()} {platform.release()}"
    page = f"""# What the order of the joins is worth

{
        text(
            "Written by `just bench-optimiser` and not by hand. The queries are derived from TPC-H,",
            "and these are no official results. *Before* has the joins in the order of the query,",
            "with every other rule on. *After* is what runs without any option. Each time is the",
            f"median of {RUNS} runs with the fastest and the slowest one behind it. A run before each",
            "of them warms the cache, and the two plans take turns. Reading the clock for each step",
            "is part of the time, and the time of the optimiser is not: it has a column of its own.",
        )
    }

{processor()}, {memory()}, {system}, one thread. {version}, {date.today().isoformat()}.

{
        text(
            "*Rows out of joins* is the sum over all joins of a plan. The *q-error* is the larger one",
            "of estimated / actual and actual / estimated rows, so 1 is exact. The *level* of a join",
            "is how many joins are on the longest way below it, with itself. Errors multiply from",
            "level to level.",
        )
    }

{"\n\n".join(sections)}

## Time of the optimiser

{
        text(
            "Tables of 100 rows, and every join has a key. An order that only exchanges the sides of",
            "a join does not count. With more than 12 tables the greedy search takes over, and the order",
            "of the query stays if that is cheaper. The times are those of EXPLAIN, which also lists the",
            "20 cheapest orders. A query that only runs does not need the list.",
        )
    }

{optimising}
"""
    target = ROOT / "docs" / "benchmarks" / "optimiser.md"
    target.write_text(page, encoding="utf-8", newline="\n")
    print(target.relative_to(ROOT).as_posix())


if __name__ == "__main__":
    main(sys.argv[1:] or ["0.1"])
