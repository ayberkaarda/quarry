"""Measures how the engine uses threads and memory, and compares it with DuckDB.

just bench-execution [SCALE] writes docs/benchmarks/execution.md. Nothing else should run on the
machine meanwhile. The time is what a program that sends the query sees until it has all rows.
"""

import json
import os
import platform
import statistics
import subprocess
import sys
import tempfile
import time
from datetime import date
from decimal import Decimal
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests" / "oracle"))

import duckdb  # noqa: E402
from storage import memory, processor, table_of, text  # noqa: E402

from data import TPCH, generate  # noqa: E402
from engine import QUERIES, TPCH_QUERIES, binary, compare  # noqa: E402
from plans import setup  # noqa: E402

RUNS = 5
THREADS = (1, 2, 4, 6, 8, 12)
AGAINST = 8
LITTLE = "256MB"
SPILLS = ("q09", "q18")


class Session:
    """The command line of the engine, which gets one text after the other."""

    def __init__(self, *arguments: str | Path):
        self.program = subprocess.Popen(
            [binary(), "--format", "json", *arguments],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            encoding="utf-8",
        )

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.program.stdin.close()
        self.program.wait()

    def ask(self, sql: str) -> tuple[float, str]:
        """The time in milliseconds and what the program has written."""
        begin = time.perf_counter()
        self.program.stdin.write(sql.rstrip().rstrip(";") + ";\nselect 'the end' as x;\n")
        self.program.stdin.flush()
        lines = []
        while (line := self.program.stdout.readline()) != '["the end"]]}\n':
            if not line:
                raise RuntimeError(f"the engine has stopped: {sql}")
            lines.append(line)
        # The last line is the head of the marker.
        return 1000 * (time.perf_counter() - begin), "".join(lines[:-1])


def is_right(session: Session, name: str, connection) -> None:
    """Fails if the result is not the one of DuckDB."""
    result = json.loads(session.ask(query_text(name))[1], parse_float=Decimal)
    compare(result, connection, query_text(name))


def query_text(name: str) -> str:
    return (QUERIES / f"{name}.sql").read_text(encoding="utf-8")


def measure(ask, names: list[str]) -> dict[str, list[float]]:
    result = {}
    for name in names:
        query = query_text(name)
        ask(query)  # warms the cache
        result[name] = [ask(query) for _ in range(RUNS)]
    return result


def ours(file: Path, names: list[str], *options: str) -> dict[str, list[float]]:
    with Session(file, *options) as session:
        return measure(lambda query: session.ask(query)[0], names)


def theirs(connection, names: list[str], threads: int) -> dict[str, list[float]]:
    connection.execute(f"set threads to {threads}")

    def ask(query: str) -> float:
        begin = time.perf_counter()
        connection.execute(query).fetchall()
        return 1000 * (time.perf_counter() - begin)

    return measure(ask, names)


def times(values: list[float]) -> str:
    return f"{statistics.median(values):.1f} ({min(values):.1f} - {max(values):.1f})"


def against(engine: dict, other: dict) -> tuple[str, float]:
    rows = []
    ratios = []
    for name in engine:
        ratio = statistics.median(engine[name]) / statistics.median(other[name])
        ratios.append(ratio)
        rows.append([name, times(engine[name]), times(other[name]), f"{ratio:.2f}"])
    return table_of(["query", "Quarry, ms", "DuckDB, ms", "ratio"], rows, {0}), statistics.geometric_mean(
        ratios
    )


def scaling(results: dict[int, dict[str, list[float]]]) -> str:
    rows = []
    for name in TPCH_QUERIES:
        medians = [statistics.median(results[threads][name]) for threads in THREADS]
        rows.append([name, f"{medians[0]:.1f}"])
        rows[-1] += [f"{medians[0] / median:.2f}" for median in medians[1:]]
    sums = [sum(statistics.median(result) for result in results[threads].values()) for threads in THREADS]
    rows.append(["all", f"{sums[0]:.1f}", *(f"{sums[0] / value:.2f}" for value in sums[1:])])
    head = ["query", "1 thread, ms", *(f"{threads} threads" for threads in THREADS[1:])]
    return table_of(head, rows, {0})


def little_memory(file: Path, connection) -> str:
    rows = []
    for name in SPILLS:
        for options in ((), ("--memory", LITTLE), ("--memory", "64MB"), ("--memory", "16MB")):
            took = ours(file, [name], "--threads", str(AGAINST), *options)[name]
            with Session(file, "--threads", str(AGAINST), *options) as session:
                document = json.loads(session.ask(f"explain (analyze, format json) {query_text(name)}")[1])
                is_right(session, name, connection)
            kept = [step["actual"]["memory"] for step in document["steps"] if step["actual"]["memory"]]
            largest = max(step["peakBytes"] for step in kept)
            spilled = sum(step["spilledBytes"] for step in kept)
            rows.append([name, options[1] if options else "no limit", times(took)])
            rows[-1] += [f"{largest / 2**20:.1f}", f"{spilled / 2**20:.1f}"]
    return table_of(["query", "limit", "ms", "largest step, MB", "in files, MB"], rows, {0, 1})


def loading(folder: Path) -> str:
    file = folder / "lineitem.csv"
    size = file.stat().st_size / 1e6
    rows = []
    for threads in THREADS:
        speeds = []
        with Session("--threads", str(threads)) as session:
            for _ in range(RUNS + 1):
                session.ask(f"create table lineitem ({TPCH['lineitem']})")
                took = session.ask(f"copy lineitem from '{file.as_posix()}' (header, delimiter ',')")[0]
                speeds.append(1000 * size / took)
                session.ask("drop table lineitem")
        del speeds[0]
        rows.append(
            [str(threads), f"{statistics.median(speeds):.0f} ({min(speeds):.0f} - {max(speeds):.0f})"]
        )
    return table_of(["threads", f"MB/s, {size:.0f} MB"], rows, set())


def tracing(file: Path) -> str:
    """How much longer the 22 queries take with EXPLAIN ANALYZE."""
    options = ("--threads", str(AGAINST))
    with Session(file, *options) as session:
        without = with_it = 0.0
        for name in TPCH_QUERIES:
            query = query_text(name)
            pairs = [
                (session.ask(query)[0], session.ask(f"explain analyze {query}")[0]) for _ in range(RUNS + 1)
            ][1:]
            without += statistics.median(pair[0] for pair in pairs)
            with_it += statistics.median(pair[1] for pair in pairs)
    return f"{100 * (with_it / without - 1):+.1f} %"


def main(scale: str) -> None:
    data = generate(scale)
    with tempfile.TemporaryDirectory() as temporary:
        folder = Path(temporary)
        file = folder / "tpch.qry"
        # Without the time limit of the tests.
        subprocess.run(
            [binary(), file], input=setup(scale), encoding="utf-8", check=True, stdout=subprocess.DEVNULL
        )
        connection = duckdb.connect(str(folder / "tpch.duckdb"))
        connection.execute(setup(scale))
        connection.execute("checkpoint")
        for name in TPCH_QUERIES:
            with Session(file) as session:
                is_right(session, name, connection)
        single = theirs(connection, TPCH_QUERIES, 1)
        many = theirs(connection, TPCH_QUERIES, AGAINST)
        results = {threads: ours(file, TPCH_QUERIES, "--threads", str(threads)) for threads in THREADS}
        little = little_memory(file, connection)
        csv = loading(data)
        trace = tracing(file)
        connection.close()
    table_many, mean_many = against(results[AGAINST], many)
    table_one, mean_one = against(results[1], single)
    version = subprocess.run(
        [binary(), "--version"], capture_output=True, text=True, check=True
    ).stdout.strip()
    system = f"{platform.system()} {platform.release()}"
    page = f"""# Threads, memory and DuckDB

{
        text(
            "Written by `just bench-execution` and not by hand. The queries are derived from TPC-H, and",
            "these are no official results and not comparable to published ones. A time is what a program",
            f"sees that sends the query and reads all rows. It is the median of {RUNS} runs with the",
            "fastest and the slowest one behind it, after one run that warms the cache. Tables are in a",
            "file of each engine.",
        )
    }

{processor()} with {os.cpu_count()} threads, {memory()}, {system}. {version}, DuckDB {duckdb.__version__},
scale {scale}, {date.today().isoformat()}. All results were compared with those of DuckDB.

## {AGAINST} threads

The geometric mean of the ratios is **{mean_many:.2f}**.

{table_many}

## One thread

The geometric mean of the ratios is **{mean_one:.2f}**.

{table_one}

## More threads

{
        text(
            "How many times faster each query is than with one thread. A machine with fewer processor",
            "cores than threads gains little from the last ones, because two threads share the units of",
            "one core.",
        )
    }

{scaling(results)}

## Little memory

{
        text(
            f"With {AGAINST} threads. The limit is for all joins, aggregates and sorts of the query",
            "together. `EXPLAIN ANALYZE` gives the memory and the bytes in files in a run of its own.",
        )
    }

{little}

## Loading a CSV file

The table `lineitem` into memory, with its statistics.

{csv}

## EXPLAIN ANALYZE

On {AGAINST} threads the time of all queries together changes by {trace} with it. Without it no clock is
read and nothing is counted.
"""
    target = ROOT / "docs" / "benchmarks" / "execution.md"
    target.write_text(page, encoding="utf-8", newline="\n")
    print(target.relative_to(ROOT).as_posix())


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "1")
