import duckdb
import pytest

from engine import run
from plans import setup


@pytest.fixture(scope="session")
def tpch(tmp_path_factory):
    tables = setup()
    connection = duckdb.connect()
    # DuckDB has the same words for all of it.
    connection.execute(tables)
    # Once from memory and once from a file, which also has statistics and zone maps.
    file = tmp_path_factory.mktemp("tpch") / "tpch.qry"
    run(tables, file=file)
    return connection, tables, file
