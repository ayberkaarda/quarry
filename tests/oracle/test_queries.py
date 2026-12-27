"""The same queries in the engine and in DuckDB: types, nulls and values have to be equal."""

import csv
import random
from datetime import date, datetime, timedelta
from pathlib import Path

import duckdb
import pytest

import random_memory
import random_queries
from engine import QUERIES, TPCH_QUERIES, compare, run
from random_joins import GOOD, check_many

SMALL_FILE = Path(__file__).with_name("small.sql")
SAMPLE = (
    "create table t (i integer, b bigint, d decimal(15,2), e decimal(4,1), w decimal(30,4), "
    "f double, s varchar, day date, ts timestamp, o boolean)"
)


@pytest.mark.parametrize("stored", [False, True], ids=["memory", "file"])
@pytest.mark.parametrize("vector_size", [3, 2048])
@pytest.mark.parametrize("query", TPCH_QUERIES)
def test_tpch(tpch, query, vector_size, stored):
    connection, setup, file = tpch
    text = (QUERIES / f"{query}.sql").read_text(encoding="utf-8")
    result = run(text, vector_size, file=file) if stored else run(setup + text, vector_size)
    compare(result[-1], connection, text)


@pytest.mark.parametrize("query", TPCH_QUERIES)
def test_tpch_with_threads(tpch, query):
    """The number of threads changes nothing, not even the order of the rows, and little memory neither."""
    connection, _, file = tpch
    text = (QUERIES / f"{query}.sql").read_text(encoding="utf-8")
    one = run(text, file=file, threads=1)[-1]
    compare(one, connection, text)
    for threads, memory in ((2, None), (3, None), (8, None), (1, "200KB"), (8, "200KB"), (8, "1MB")):
        assert run(text, file=file, threads=threads, memory=memory)[-1] == one, f"{threads} {memory}"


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
    stored = path.with_suffix(".qry")
    run(setup, file=stored)
    return connection, setup, stored


SMALL = [line.removesuffix(";") for line in SMALL_FILE.read_text(encoding="utf-8").splitlines()[1:]]


@pytest.mark.parametrize("query", SMALL)
def test_small(sample, query):
    connection, setup, stored = sample
    for vector_size in (7, 2048):
        compare(run(f"{setup}{query};", vector_size)[-1], connection, query)
        compare(run(f"{query};", vector_size, file=stored)[-1], connection, query)
    for memory in (None, "100KB"):
        many = run(f"{setup}{query};", threads=8, morsel_rows=100, memory=memory)
        compare(many[-1], connection, query)


def test_random_joins():
    """`uv run random_joins.py SEED SECONDS` runs more of them."""
    results = check_many(1, range(400))
    wrong = [f"{kind}\n{text}" for kind, text in results if kind not in GOOD]
    assert not wrong, "\n\n".join(wrong)
    # The generator should not drift into queries that say nothing.
    assert sum(kind == "same" for kind, _ in results) > 300


def test_random_queries():
    """`uv run random_queries.py SEED SECONDS` runs more of them."""
    results = random_queries.check_many(1, range(400))
    wrong = [f"{kind}\n{text}" for kind, text in results if kind not in random_queries.GOOD]
    assert not wrong, "\n\n".join(wrong)
    assert sum(kind == "same" for kind, _ in results) > 300


def test_random_memory():
    """`uv run random_memory.py SEED SECONDS` runs more of them."""
    results = random_memory.check_many(1, range(48))
    wrong = [f"{kind}\n{text}" for kind, text in results if kind not in random_memory.GOOD]
    assert not wrong, "\n\n".join(wrong)
    assert sum(kind == "same" for kind, _ in results) > 40
