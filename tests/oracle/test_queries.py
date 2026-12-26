"""The same queries in the engine and in DuckDB: types, nulls and values have to be equal."""

import csv
import random
from datetime import date, datetime, timedelta
from pathlib import Path

import duckdb
import pytest

from data import generate
from engine import compare, run
from random_joins import GOOD, check_many

QUERIES = Path(__file__).resolve().parents[1] / "fuzz" / "corpus" / "sql"
SMALL_FILE = Path(__file__).with_name("small.sql")
SAMPLE = (
    "create table t (i integer, b bigint, d decimal(15,2), e decimal(4,1), w decimal(30,4), "
    "f double, s varchar, day date, ts timestamp, o boolean)"
)


# The types of the generator, not the ones that a CSV reader would guess.
TPCH = {
    "region": "r_regionkey bigint, r_name varchar, r_comment varchar",
    "nation": "n_nationkey bigint, n_name varchar, n_regionkey bigint, n_comment varchar",
    "supplier": "s_suppkey bigint, s_name varchar, s_address varchar, s_nationkey bigint, s_phone varchar, "
    "s_acctbal decimal(15,2), s_comment varchar",
    "customer": "c_custkey bigint, c_name varchar, c_address varchar, c_nationkey bigint, c_phone varchar, "
    "c_acctbal decimal(15,2), c_mktsegment varchar, c_comment varchar",
    "part": "p_partkey bigint, p_name varchar, p_mfgr varchar, p_brand varchar, p_type varchar, "
    "p_size bigint, p_container varchar, p_retailprice decimal(15,2), p_comment varchar",
    "partsupp": "ps_partkey bigint, ps_suppkey bigint, ps_availqty bigint, ps_supplycost decimal(15,2), "
    "ps_comment varchar",
    "orders": "o_orderkey bigint, o_custkey bigint, o_orderstatus varchar, o_totalprice decimal(15,2), "
    "o_orderdate date, o_orderpriority varchar, o_clerk varchar, o_shippriority bigint, o_comment varchar",
    "lineitem": "l_orderkey bigint, l_partkey bigint, l_suppkey bigint, l_linenumber bigint, "
    "l_quantity decimal(15,2), l_extendedprice decimal(15,2), l_discount decimal(15,2), "
    "l_tax decimal(15,2), l_returnflag varchar, l_linestatus varchar, l_shipdate date, "
    "l_commitdate date, l_receiptdate date, l_shipinstruct varchar, l_shipmode varchar, "
    "l_comment varchar",
}


@pytest.fixture(scope="session")
def tpch():
    folder = generate("0.01")
    connection = duckdb.connect()
    setup = ""
    for table, columns in TPCH.items():
        create = f"create table {table} ({columns})"
        path = (folder / f"{table}.csv").as_posix()
        connection.execute(create)
        connection.execute(f"copy {table} from '{path}' (header, delimiter ',')")
        setup += f"{create};\ncopy {table} from '{path}' (header, delimiter ',');\n"
    return connection, setup


@pytest.mark.parametrize("vector_size", [3, 2048])
@pytest.mark.parametrize("query", [f"q{number:02}" for number in range(1, 23)])
def test_tpch(tpch, query, vector_size):
    connection, setup = tpch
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


def test_random_joins():
    """`uv run random_joins.py SEED SECONDS` runs more of them."""
    results = check_many(1, range(400))
    wrong = [f"{kind}\n{text}" for kind, text in results if kind not in GOOD]
    assert not wrong, "\n\n".join(wrong)
    # The generator should not drift into queries that say nothing.
    assert sum(kind == "same" for kind, _ in results) > 300
