"""The tables that the studio opens, and the queries that it shows for them."""

import csv
import hashlib
import json
import subprocess

import duckdb
import pytest

from engine import ROOT, binary, compare, run
from test_optimiser import documents

QUERIES = json.loads((ROOT / "studio" / "src" / "engine" / "sample-queries.json").read_text(encoding="utf-8"))
# The columns, how many rows there are, and a checksum of them as CSV. They are the same on every system,
# because the page of the studio talks about what is in them.
TABLES = {
    "stations": ("station_id integer, name varchar, region varchar", 40, "f8c390794707e9a6"),
    "tracks": (
        "track_id integer, title varchar, genre varchar, release_year integer",
        30_000,
        "470e8971f414daa4",
    ),
    "credits": ("track_id integer, musician varchar, instrument varchar", 120_265, "0bbcdbb59ad29195"),
    "plays": (
        "track_id integer, station_id integer, played_on date, seconds integer, listeners integer",
        600_000,
        "72c8ec56af3ab8bc",
    ),
}


@pytest.fixture(scope="module")
def sample(tmp_path_factory):
    """The sample in a file of the engine, and the same rows in DuckDB."""
    folder = tmp_path_factory.mktemp("sample")
    file = folder / "sample.qry"
    subprocess.run([binary(), file, "--sample", "-c", "select 1"], check=True, capture_output=True)
    connection = duckdb.connect()
    texts = {}
    for table, (columns, _, _) in TABLES.items():
        command = [binary(), file, "--format", "csv", "-c", f"select * from {table}"]
        text = subprocess.run(command, check=True, capture_output=True).stdout.replace(b"\r\n", b"\n")
        (folder / f"{table}.csv").write_bytes(text)
        path = (folder / f"{table}.csv").as_posix()
        connection.execute(f"create table {table} ({columns}); copy {table} from '{path}' (header true)")
        texts[table] = text
    return file, connection, texts


def test_tables(sample):
    _, _, texts = sample
    for table, (_, rows, checksum) in TABLES.items():
        assert texts[table].count(b"\n") - 1 == rows
        assert hashlib.sha256(texts[table]).hexdigest()[:16] == checksum, table


def test_names_of_musicians(sample):
    """They are put together from syllables, so that they mean nobody."""
    _, _, texts = sample
    names = {row[1] for row in csv.reader(texts["credits"].decode().splitlines()[1:])}
    assert len(names) > 1_000
    assert all(len(name.split()) == 2 and name.isascii() for name in names)


@pytest.mark.parametrize("query", QUERIES, ids=[query["id"] for query in QUERIES])
def test_query(sample, query):
    file, connection, _ = sample
    compare(run(query["sql"], file=file)[-1], connection, query["sql"])


@pytest.mark.parametrize("query", QUERIES, ids=[query["id"] for query in QUERIES])
def test_places(sample, query):
    """Places are parts of the query, also after a change of the text in front of it."""
    file, _, _ = sample
    text = f"/* \u011f\u20ac */ explain (format json) {query['sql']}"
    [document] = documents(text, file)
    written = document["query"].encode()
    for node in document["syntax"]:
        part = written[node["where"]["begin"] : node["where"]["end"]].decode()
        assert part, node
        if node["kind"] == "column":
            assert part == node["text"], node
    scans = [step for step in document["steps"] if step["operation"] == "scan"]
    for scan in scans:
        [place] = scan["places"]
        table = written[place["begin"] : place["end"]].decode().split()[0]
        assert scan["text"].startswith(f"scan {table}")
        assert written[: place["begin"]].count(b"\n") + 1 == place["line"]
