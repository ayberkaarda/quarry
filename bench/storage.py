"""Measures how small the columns of the TPC-H-derived tables become, and how much the queries skip.

just bench-storage [SCALE] writes docs/benchmarks/storage.md. The numbers are counted and not
timed, so they are the same on every machine.
"""

import os
import platform
import subprocess
import sys
import tempfile
import textwrap
from datetime import date
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests" / "oracle"))

from data import TPCH, generate  # noqa: E402
from engine import binary, run  # noqa: E402

QUERIES = ROOT / "tests" / "fuzz" / "corpus" / "sql"
# The tables with a date, and the column that they are sorted by for the second measurement.
SORTED = {"orders": "o_orderdate", "lineitem": "l_shipdate"}


def processor() -> str:
    if sys.platform == "win32":
        import winreg

        path = r"HARDWARE\DESCRIPTION\System\CentralProcessor\0"
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, path) as key:
            return winreg.QueryValueEx(key, "ProcessorNameString")[0].strip()
    for line in Path("/proc/cpuinfo").read_text(encoding="utf-8").splitlines():
        if line.startswith("model name"):
            return line.split(":", 1)[1].strip()
    return platform.machine()


def memory() -> str:
    if sys.platform == "win32":
        command = [
            "powershell",
            "-NoProfile",
            "-Command",
            "(Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory",
        ]
        size = int(subprocess.run(command, capture_output=True, text=True, check=True).stdout)
    else:
        size = os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES")
    return f"{round(size / 2**30)} GB"


def rows_of(result: dict) -> list[dict]:
    names = [column["name"] for column in result["columns"]]
    return [dict(zip(names, row, strict=True)) for row in result["rows"]]


def columns_of(file: Path, table: str) -> list[dict]:
    return rows_of(run(f".columns {table}\n", file=file)[0])


def scans_of(file: Path, query: str) -> list[dict]:
    return [
        row
        for row in rows_of(run(f"explain analyze {query}", file=file)[0])
        if row["groups_read"] is not None
    ]


def number(value: int) -> str:
    return f"{value:,}"


def share(part: int, whole: int) -> str:
    return f"{100 * part / whole:.1f} %" if whole else "-"


def text(*parts: str) -> str:
    return textwrap.fill(" ".join(parts), 115, break_long_words=False, break_on_hyphens=False)


def table_of(head: list[str], rows: list[list[str]], texts: set[int]) -> str:
    """`texts` are the numbers of the columns that have no numbers in them."""
    lines = [head, ["---" if index in texts else "---:" for index in range(len(head))], *rows]
    return "\n".join("| " + " | ".join(line) + " |" for line in lines)


def skipped(file: Path, rows: dict[str, int]) -> dict[str, tuple[int, int, int, int]]:
    """For each query: segments skipped and all, rows read and all."""
    result = {}
    for path in sorted(QUERIES.glob("q[0-9][0-9].sql")):
        scans = scans_of(file, path.read_text(encoding="utf-8"))
        tables = [scan["plan"].split("scan ", 1)[1].split(":")[0].split(" ")[0] for scan in scans]
        jumped = sum(scan["segments_skipped"] for scan in scans)
        result[path.stem] = (
            jumped,
            jumped + sum(scan["segments_read"] for scan in scans),
            sum(scan["rows"] for scan in scans),
            sum(rows[table] for table in tables),
        )
    return result


def main(scale: str) -> None:
    folder = generate(scale)
    with tempfile.TemporaryDirectory() as temporary:
        file = Path(temporary) / "tpch.qry"
        setup = "".join(
            f"create table {table} ({columns});\n"
            f"copy {table} from '{(folder / f'{table}.csv').as_posix()}' (header, delimiter ',');\n"
            for table, columns in TPCH.items()
        )
        run(setup, file=file)
        by_date = Path(temporary) / "sorted.qry"
        by_date.write_bytes(file.read_bytes())
        for table, column in SORTED.items():
            # A new table with the old name, because there is no ALTER TABLE.
            run(
                f"create table t as select * from {table} order by {column};\n"
                f"drop table {table};\ncreate table {table} as select * from t;\ndrop table t;\n",
                file=by_date,
            )
        rows = {table: run(f"select count(*) from {table};", file=file)[0]["rows"][0][0] for table in TPCH}
        stored = {table: columns_of(file, table) for table in TPCH}
        stored_by_date = {table: columns_of(by_date, table) for table in SORTED}
        sizes = (file.stat().st_size, by_date.stat().st_size)
        as_loaded = skipped(file, rows)
        when_sorted = skipped(by_date, rows)
        version = subprocess.run([binary(), "--version"], capture_output=True, text=True, check=True)

    def total(columns: list[dict], name: str) -> int:
        return sum(column[name] for column in columns)

    tables = []
    for table, columns in stored.items():
        csv = (folder / f"{table}.csv").stat().st_size
        plain, small = total(columns, "plain_bytes"), total(columns, "stored_bytes")
        tables.append(
            [table, number(rows[table]), number(csv), number(plain), number(small), share(small, plain)]
        )
    everything = [column for columns in stored.values() for column in columns]
    csv = sum((folder / f"{table}.csv").stat().st_size for table in TPCH)
    plain, small = total(everything, "plain_bytes"), total(everything, "stored_bytes")
    tables.append(
        [
            "**all**",
            number(sum(rows.values())),
            number(csv),
            number(plain),
            number(small),
            share(small, plain),
        ]
    )

    details = []
    for table, columns in stored.items():
        for index, column in enumerate(columns):
            line = [column["column"], column["type"], column["encoding"], number(column["plain_bytes"])]
            line += [number(column["stored_bytes"]), share(column["stored_bytes"], column["plain_bytes"])]
            line.append(f"{8 * column['stored_bytes'] / rows[table]:.1f}")
            if table in SORTED:
                other = stored_by_date[table][index]
                line += [other["encoding"], share(other["stored_bytes"], other["plain_bytes"])]
            else:
                line += ["", ""]
            details.append(line)
    nothing = [column for column in everything if column["stored_bytes"] >= column["plain_bytes"]]
    text_bytes = sum(column["stored_bytes"] for column in nothing)

    queries = []
    for name, (jumped, segments, read, whole) in as_loaded.items():
        other = when_sorted[name]
        queries.append(
            [name, f"{jumped} of {segments}", share(jumped, segments), share(whole - read, whole)]
            + [f"{other[0]} of {other[1]}", share(other[0], other[1]), share(other[3] - other[2], other[3])]
        )

    def sums(results: dict) -> list[int]:
        return [sum(values) for values in zip(*results.values(), strict=True)]

    a, b = sums(as_loaded), sums(when_sorted)
    queries.append(
        ["**all**", f"{a[0]} of {a[1]}", share(a[0], a[1]), share(a[3] - a[2], a[3])]
        + [f"{b[0]} of {b[1]}", share(b[0], b[1]), share(b[3] - b[2], b[3])]
    )

    system = {"win32": "Windows", "linux": "Linux"}.get(sys.platform, sys.platform)
    groups = {table: -(-count // 122880) for table, count in rows.items()}
    names = ", ".join(f"`{column['column']}`" for column in nothing)
    plain_and_stored = ["Plain, bytes", "Stored, bytes", "Stored / plain"]
    skips = ["Segments skipped", "Share", "Rows not read"]
    page = [
        "# Storage: compression and skipped segments",
        text(
            f"Measured on {date.today()} with {version.stdout.strip()} by",
            f"[bench/storage.py](../../bench/storage.py), on {processor()} with {os.cpu_count()}",
            f"hardware threads and {memory()} of memory, {system}. The numbers are counts of bytes,",
            "segments and rows and not times, so they are the same on every machine. `just",
            f"bench-storage {scale}` writes this page again.",
        ),
        text(
            f"The tables are derived from TPC-H at scale {scale}. This is not the TPC-H benchmark, and",
            "the results cannot be compared with published ones.",
        ),
        "## How it was measured",
        text(
            'Every CSV file is loaded with `COPY` into a `.qry` file. "Plain" is what the values need',
            "without an encoding: 4 or 8 bytes for a number, 16 for a long `DECIMAL`, and for a text",
            'its bytes and a packed length. "Stored" is the size of all segments of the column, with',
            "the marks of the nulls.",
        ),
        text(
            "The 22 queries run with `EXPLAIN ANALYZE`, and the counters of all scans are added up. A",
            "segment is one column of one row group of 122,880 rows. Only columns that a query uses",
            "count, so unused columns make no number better.",
        ),
        text(
            "Everything is measured twice: with the rows in the order of the generator, and with",
            "`orders` sorted by `o_orderdate` and `lineitem` sorted by `l_shipdate`.",
        ),
        "## Tables",
        table_of(["Table", "Rows", "CSV, bytes", *plain_and_stored], tables, {0}),
        text(
            f"The file has {number(sizes[0])} bytes. {number(sizes[0] - small)} of them are the list of",
            f"tables with zone maps and statistics. With both tables sorted it has {number(sizes[1])}",
            "bytes.",
        ),
        "## Columns",
        "The last two columns are for the sorted tables.",
        table_of(
            ["Column", "Type", "Encoding", *plain_and_stored, "Bits per value"]
            + ["Sorted: encoding", "Sorted: stored / plain"],
            details,
            {0, 1, 2, 7},
        ),
        text(
            f"An encoding gains nothing for {len(nothing)} of {len(everything)} columns: {names}. These",
            f"are {share(text_bytes, small)} of the stored bytes. They are texts that hardly repeat as a",
            "whole. There is no compression inside of texts.",
        ),
        "## Skipped by the queries",
        '"Rows not read" are rows of row groups that were skipped as a whole.',
        table_of(["Query", *skips, f"Sorted: {skips[0].lower()}", *skips[1:]], queries, {0}),
        text(
            f"Row groups have a fixed size, and at this scale `lineitem` has {groups['lineitem']} of",
            f"them and `orders` {groups['orders']}. The dates of the generator are spread over the whole",
            "table. So in its order every row group has almost all dates, and no query can skip one by",
            "date. Zone maps only help if a table is sorted, or loaded in the order of something that",
            "queries ask for.",
        ),
    ]
    path = ROOT / "docs" / "benchmarks" / "storage.md"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n\n".join(page) + "\n", encoding="utf-8", newline="\n")
    print(path.relative_to(ROOT).as_posix())


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "0.1")
