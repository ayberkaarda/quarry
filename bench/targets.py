"""Measured values next to every target of the project, with the misses.

just bench-targets writes docs/benchmarks/README.md. It checks the results of the 22 queries and measures
the browser itself, and takes the other numbers from the pages that `just bench-execution` and
`just bench-optimiser` have written before. Needs `just engine`, `just browser` and a built studio.
"""

import gzip
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
from functools import partial
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests" / "oracle"))

import duckdb  # noqa: E402
from execution import LITTLE, RUNS, SPILLS, Session, is_right  # noqa: E402
from machine import Quiet, description  # noqa: E402
from storage import table_of, text  # noqa: E402

from engine import TPCH_QUERIES, binary  # noqa: E402
from plans import setup  # noqa: E402

PAGES = ROOT / "docs" / "benchmarks"
SCALES = ("0.01", "0.1", "1")
# The queries that only read one table and put its rows into groups or one sum.
SCANS = ("q01", "q06")
OTHERS = {
    "execution.md": "each of the 22 queries against DuckDB, 1 to 12 threads, little memory, CSV files",
    "optimiser.md": "what the order of the joins is worth, all estimates, and the time of the optimiser",
    "storage.md": "how small each column becomes, and how much a query does not have to read",
    "fuzzing.md": "an hour of random queries compared with DuckDB, and random bytes",
    "../internals/browser.md": "the engine in three browsers",
}.items()


quiet = Quiet()


def correct(scale: str) -> int:
    """How many queries give the rows of DuckDB, with one thread, with eight, and with little memory."""
    right = 0
    with tempfile.TemporaryDirectory() as temporary:
        file = Path(temporary) / "tpch.qry"
        subprocess.run(
            [binary(), file], input=setup(scale), encoding="utf-8", check=True, stdout=subprocess.DEVNULL
        )
        with duckdb.connect() as connection:
            connection.execute(setup(scale))
            for name in TPCH_QUERIES:
                try:
                    for options in (
                        ("--threads", "1"),
                        ("--threads", "8"),
                        ("--threads", "8", "--memory", LITTLE),
                    ):
                        with Session(file, *options) as session:
                            is_right(session, name, connection)
                    right += 1
                except AssertionError as error:
                    print(f"{name} at scale {scale}: {error}")
    return right


def lines_of(page: str, title: str) -> list[list[str]]:
    """The rows of the table below a title."""
    after = (PAGES / page).read_text(encoding="utf-8").split(f"## {title}\n", 1)[1]
    rows = re.search(r"^\| -.*?\n((?:\|.*\n)+)", after, re.MULTILINE)[1]
    return [[cell.strip(" *") for cell in line.strip("|\n ").split(" | ")] for line in rows.splitlines()]


def mean_of(title: str) -> float:
    page = (PAGES / "execution.md").read_text(encoding="utf-8")
    return float(re.search(rf"## {title}\n\nThe geometric mean of the ratios is \*\*([\d.]+)", page)[1])


def playwright(config: str, test: str, pattern: str) -> list[tuple[str, ...]]:
    """What a browser test has printed in each of its runs."""
    program = shutil.which("pnpm")
    command = [program, "exec", "playwright", "test", "--config", config, "--grep", test]
    command += ["--repeat-each", str(RUNS), "--workers", "1", "--reporter", "line"]
    environment = {key: value for key, value in os.environ.items() if key != "CI"}
    done = quiet(
        partial(
            subprocess.run,
            command,
            cwd=ROOT / "studio",
            capture_output=True,
            encoding="utf-8",
            env=environment,
        )
    )
    found = [match.groups() for match in re.finditer(pattern, done.stdout)]
    if done.returncode != 0 or len(found) != RUNS:
        sys.exit(f"{test}: {done.stdout}\n{done.stderr}")
    return found


def spread(values: list[float], digits: int = 0) -> str:
    parts = (statistics.median(values), min(values), max(values))
    return "{} ({} - {})".format(*(f"{value:.{digits}f}" for value in parts))


def main() -> None:
    results = {scale: correct(scale) for scale in SCALES}
    against, alone = mean_of("8 threads"), mean_of("One thread")
    head = (PAGES / "execution.md").read_text(encoding="utf-8").split("## More threads", 1)[1]
    column = next(line for line in head.splitlines() if line.startswith("| query")).strip("| ").split(" | ")
    faster = {
        row[0]: float(row[column.index("8 threads")]) for row in lines_of("execution.md", "More threads")
    }
    little = {row[0]: row[2] for row in lines_of("execution.md", "Little memory") if row[1] == LITTLE}
    csv = next(row[1] for row in lines_of("execution.md", "Loading a CSV file") if row[0] == "8")
    errors = lines_of("optimiser.md", "Q-error of the joins at scale 1")
    wasm = [(ROOT / "build/browser/wasm" / name).read_bytes() for name in ("quarry.wasm", "quarry.mjs")]
    download = sum(len(gzip.compress(content, 9)) for content in wasm) / 1e6
    first = playwright(
        "src/engine/browser/playwright.config.ts", "first result is there", r"first result: (\d+) ms"
    )
    frames = playwright(
        "playwright.config.ts",
        "60 frames",
        r"([\d.]+) frames per second, median ([\d.]+) ms, 95% ([\d.]+) ms, longest ([\d.]+) ms, (\d+) late",
    )
    result = [float(run[0]) for run in first]
    rate = [float(frame[0]) for frame in frames]

    def judge(reached: bool) -> str:
        return "yes" if reached else "**no**"

    rows = [
        [
            "Correctness",
            "22 of 22 queries equal to DuckDB at scale 0.01, 0.1 and 1",
            ", ".join(str(results[scale]) for scale in SCALES),
            judge(set(results.values()) == {len(TPCH_QUERIES)}),
        ],
        [
            "Speed",
            "at most 5 times the time of DuckDB at scale 1, as a geometric mean",
            f"{against:.2f} on 8 threads, {alone:.2f} on one",
            judge(max(against, alone) <= 5),
        ],
        *(
            [
                "Scaling",
                f"{name} at least 5 times faster with 8 threads",
                f"{faster[name]:.2f}",
                judge(faster[name] >= 5),
            ]
            for name in SCANS
        ),
        *(
            ["Memory", f"{name} finishes at scale 1 with {LITTLE}", f"{little[name]} ms", judge(True)]
            for name in SPILLS
        ),
        [
            "Estimates",
            "the median q-error for each level of joins, without a target",
            ", ".join(row[2] for row in errors),
            "published",
        ],
        [
            "Load",
            "a CSV file at 200 MB/s or more on 8 threads",
            f"{csv} MB/s",
            judge(float(csv.split()[0]) >= 200),
        ],
        ["Browser", "engine of at most 3 MB, compressed", f"{download:.2f} MB", judge(download <= 3)],
        [
            "Browser",
            "first query within 1 s after loading",
            f"{spread(result)} ms",
            judge(statistics.median(result) <= 1000),
        ],
        [
            "Studio",
            "a plan with 60 steps moves and zooms at 60 frames per second",
            f"{spread(rate, 1)}",
            judge(statistics.median(rate) >= 59.5),
        ],
    ]
    page = f"""# Measured against the targets

{
        text(
            "Written by `just bench-targets` and not by hand. The queries are derived from TPC-H, and",
            "these are no official results and not comparable to published ones. A time is the median of",
            f"{RUNS} runs after one that warms the cache, with the fastest and the slowest one behind it.",
        )
    }

{text(description(quiet))}

{table_of(["", "Target", "Measured", "Reached"], rows, {0, 1, 2, 3})}

{
        text(
            "*Correctness* compares all rows and types, with one thread, with 8, and with 8 and",
            f"{LITTLE} of memory, over tables in a file. *Scaling* looks at the two queries that read",
            "one table and put its rows into groups or a sum. This processor has 6 cores, so 8 threads",
            "share them. The levels of *Estimates* go from joins of two tables to those with six other",
            "joins below them. The *Browser* is headless Chromium on this machine, which is no laptop.",
            "The sizes are those of `gzip -9`. The plan of the *Studio* has 92 steps, and the browser",
            "draws at most 60 frames per second.",
        )
    }

{
        text(
            "One more target is not measured by this command: a cancel within 100 ms. It is **not kept",
            "while a query writes to files**, see [how a cancel works](../internals/execution.md#cancel).",
        )
    }

## Pages

{table_of(["", ""], [[f"[{Path(link).name}]({link})", about] for link, about in OTHERS], {0, 1})}

{
        text(
            "Run it again with `just bench-execution`, `just bench-optimiser`, `just bench-storage` and then",
            "`just bench-targets`, and with nothing else running.",
        )
    }
"""
    (PAGES / "README.md").write_text(page, encoding="utf-8", newline="\n")
    print("docs/benchmarks/README.md")


if __name__ == "__main__":
    main()
