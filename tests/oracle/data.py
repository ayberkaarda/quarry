"""Generates the tables that the comparison with DuckDB uses.

uv run data.py SCALE writes data/tpch-SCALE/*.csv. The generator is an extension
of DuckDB. It is downloaded once into data/extensions; afterwards nothing here
needs a network. The tables are derived from TPC-H and are not the benchmark.
"""

import sys
from pathlib import Path

import duckdb

DATA = Path(__file__).resolve().parents[2] / "data"
TABLES = ["region", "nation", "supplier", "customer", "part", "partsupp", "orders", "lineitem"]


def connect() -> duckdb.DuckDBPyConnection:
    extensions = DATA / "extensions"
    extensions.mkdir(parents=True, exist_ok=True)
    connection = duckdb.connect(config={"extension_directory": str(extensions)})
    if not list(extensions.rglob("tpch.duckdb_extension")):
        connection.execute("INSTALL tpch")
    connection.execute("LOAD tpch")
    return connection


def generate(scale: str) -> Path:
    folder = DATA / f"tpch-{scale}"
    if folder.exists():
        return folder
    connection = connect()
    connection.execute(f"CALL dbgen(sf = {float(scale)})")
    unfinished = DATA / f"tpch-{scale}.unfinished"
    unfinished.mkdir(parents=True, exist_ok=True)
    for table in TABLES:
        connection.execute(
            f"COPY {table} TO '{(unfinished / f'{table}.csv').as_posix()}' (HEADER, DELIMITER ',')"
        )
    unfinished.rename(folder)
    return folder


if __name__ == "__main__":
    print(generate(sys.argv[1] if len(sys.argv) > 1 else "0.01"))
