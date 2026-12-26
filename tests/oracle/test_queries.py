"""The same queries in the engine and in DuckDB: types, nulls and values have to be equal."""

import csv
import random
from datetime import date, datetime, timedelta
from pathlib import Path

import duckdb
import pytest

from data import generate
from engine import compare, run

QUERIES = Path(__file__).resolve().parents[1] / "fuzz" / "corpus" / "sql"
SMALL_FILE = Path(__file__).with_name("small.sql")
SAMPLE = (
    "create table t (i integer, b bigint, d decimal(15,2), e decimal(4,1), w decimal(30,4), "
    "f double, s varchar, day date, ts timestamp, o boolean)"
)


@pytest.fixture(scope="session")
def lineitem():
    path = (generate("0.01") / "lineitem.csv").as_posix()
    connection = duckdb.connect()
    # The types of the generator, not the ones that a CSV reader would guess.
    connection.execute(
        "create table lineitem (l_orderkey bigint, l_partkey bigint, l_suppkey bigint, l_linenumber bigint, "
        "l_quantity decimal(15,2), l_extendedprice decimal(15,2), l_discount decimal(15,2), "
        "l_tax decimal(15,2), l_returnflag varchar, l_linestatus varchar, l_shipdate date, "
        "l_commitdate date, l_receiptdate date, l_shipinstruct varchar, l_shipmode varchar, "
        "l_comment varchar)"
    )
    create = connection.execute("select sql from duckdb_tables()").fetchone()[0]
    connection.execute(f"copy lineitem from '{path}' (header, delimiter ',')")
    return connection, f"{create}\ncopy lineitem from '{path}' (header, delimiter ',');\n"


@pytest.mark.parametrize("vector_size", [3, 2048])
@pytest.mark.parametrize("query", ["q01", "q06"])
def test_tpch(lineitem, query, vector_size):
    connection, setup = lineitem
    text = (QUERIES / f"{query}.sql").read_text(encoding="utf-8")
    compare(run(setup + text, vector_size)[-1], connection, text)


@pytest.fixture(scope="session")
def sample(tmp_path_factory):
    """Random rows with many nulls and few different values."""
    source = random.Random(1)
    words = ["", "a", "ab", "b", "B", "héllo", "x,y", 'say "yes"', "two\nlines", "%_"]

    def maybe(value):
        return None if source.random() < 0.2 else value

    rows = [
        [
            maybe(source.randint(-20, 20)),
            maybe(source.randint(-(10**12), 10**12)),
            maybe(f"{source.randint(-(10**6), 10**6) / 100:.2f}"),
            maybe(f"{source.randint(-99, 99) / 10:.1f}"),
            maybe(f"{source.randint(-(10**20), 10**20)}.{source.randint(0, 9999):04}"),
            maybe(repr(source.uniform(-100, 100))),
            maybe(source.choice(words)),
            maybe(date(2020, 1, 1) + timedelta(days=source.randint(-1000, 1000))),
            maybe(datetime(1970, 1, 1) + timedelta(seconds=source.randint(-(10**9), 10**9))),
            maybe(source.choice(["true", "false"])),
        ]
        for _ in range(3000)
    ]
    path = tmp_path_factory.mktemp("sample") / "t.csv"
    with path.open("w", encoding="utf-8", newline="") as file:
        # None is written as nothing, and an empty text gets quotes.
        writer = csv.writer(file, quoting=csv.QUOTE_NOTNULL)
        writer.writerow(["i", "b", "d", "e", "w", "f", "s", "day", "ts", "o"])
        writer.writerows(rows)
    setup = f"{SAMPLE};\ncopy t from '{path.as_posix()}' (header);\n"
    connection = duckdb.connect()
    connection.execute(SAMPLE)
    connection.execute(f"copy t from '{path.as_posix()}' (header, allow_quoted_nulls false)")
    return connection, setup


SMALL = [line.removesuffix(";") for line in SMALL_FILE.read_text(encoding="utf-8").splitlines()[1:]]


@pytest.mark.parametrize("query", SMALL)
def test_small(sample, query):
    connection, setup = sample
    for vector_size in (7, 2048):
        compare(run(f"{setup}{query};", vector_size)[-1], connection, query)
