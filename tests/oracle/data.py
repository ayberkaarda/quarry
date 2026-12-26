"""Generates the tables that the comparison with DuckDB uses.

uv run data.py SCALE writes data/tpch-SCALE/*.csv. The generator is an extension
of DuckDB. It is downloaded once into data/extensions; afterwards nothing here
needs a network. The tables are derived from TPC-H and are not the benchmark.
"""

import sys
from pathlib import Path

import duckdb

DATA = Path(__file__).resolve().parents[2] / "data"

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
    for table in TPCH:
        connection.execute(
            f"COPY {table} TO '{(unfinished / f'{table}.csv').as_posix()}' (HEADER, DELIMITER ',')"
        )
    unfinished.rename(folder)
    return folder


if __name__ == "__main__":
    print(generate(sys.argv[1] if len(sys.argv) > 1 else "0.01"))
