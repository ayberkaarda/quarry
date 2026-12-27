"""The random comparison accepts some differences from DuckDB. These are none of them."""

import duckdb
import pytest

from random_joins import divides_by_zero, fails_in_subquery, is_behind_limit
from random_queries import GOOD, compare_with

TABLES = """create table a as select 1 as k, 2147483647 as i union all select 2, 5;
create table b as select 1 as k, 7 as i union all select 3, 2147483647;"""


def kind_of(query: str, ours, conditions: list[str], where: str = "") -> str:
    parts = {
        "rows": f"a as x join b as y on {' and '.join(conditions)}",
        "word": "join",
        "conditions": conditions,
        "where": where,
    }
    with duckdb.connect() as connection:
        connection.execute(TABLES)
        return compare_with(connection, ours, query, "", parts)[0]


def error_at(query: str, text: str, message: str) -> str:
    line = f"line 1: {query}"
    return f"{message}\n{line}\n{' ' * line.index(text)}{'^' * len(text)}\n"


def result(*values: int) -> dict:
    return {"columns": [{"name": "c0", "type": "INTEGER"}], "rows": [[value] for value in values]}


@pytest.mark.parametrize(
    "message",
    ["", "internal error: no column\n", "damaged: a segment has another checksum\n", "out of memory: JOIN\n"],
)
def test_an_error_about_something_else(message):
    kind = kind_of("select x.k as c0 from a as x join b as y on x.k = y.k", message, ["x.k = y.k"])
    assert kind not in GOOD


@pytest.mark.parametrize("text", ["y.i + 1", "x.k + 1"])
def test_an_error_that_the_values_do_not_have(text):
    query = f"select ({text}) as c0 from a as x join b as y on x.k = y.k"
    ours = error_at(query, text, "overflow: 7 + 1 does not fit in INTEGER")
    assert kind_of(query, ours, ["x.k = y.k"]) not in GOOD


def test_a_division_by_something_else_than_zero():
    query = "select (x.k / y.i) as c0 from a as x join b as y on x.k = y.k"
    ours = error_at(query, "x.k / y.i", "error: division by zero: 1.0 / 0")
    assert kind_of(query, ours, ["x.k = y.k"]) not in GOOD


def test_an_error_that_the_engine_does_not_notice():
    query = "select (x.i + 1) as c0 from a as x join b as y on x.k = y.k"
    assert kind_of(query, result(-2147483648), ["x.k = y.k"]) not in GOOD


def test_a_key_that_is_too_large():
    conditions = ["(x.i + 1) = y.k"]
    query = f"select x.k as c0 from a as x join b as y on {conditions[0]}"
    assert kind_of(query, result(), conditions) not in GOOD
    # But the second condition is not computed for a row that the first one leaves out.
    conditions = ["x.k = y.k", "(y.i + 1) = x.i"]
    query = f"select x.k as c0 from a as x join b as y on {' and '.join(conditions)}"
    assert kind_of(query, result(), conditions) in GOOD


def test_another_type_only_for_nulls():
    query = "select extract(year from nullif(date '2026-12-31', date '2026-12-31')) as c0 from a as x"
    columns = [{"name": "c0", "type": "BIGINT"}]
    assert kind_of(query, {"columns": columns, "rows": [[None], [None]]}, []) in GOOD
    assert kind_of(query, {"columns": columns, "rows": [[None], [1]]}, []) not in GOOD
    assert kind_of(query, {"columns": columns, "rows": [[None]]}, []) not in GOOD


def test_a_division_by_zero_that_duckdb_does_not_confirm():
    with duckdb.connect() as connection:
        connection.execute(TABLES)
        assert divides_by_zero(connection, "select 12 / (coalesce(x.k, 1) - 1) from a as x")
        assert not divides_by_zero(connection, "select 12 / (coalesce(x.k, 1) - 5) from a as x")
        assert not divides_by_zero(connection, "select x.k from a as x")


def test_an_error_behind_a_limit():
    tables = "create table a as select 1 as k union all select 0;\n"
    where = "select count(*) from (select x.k from a as x where 12 / x.k > 1 limit 1) as limited"
    error = error_at(where, "12 / x.k", "error: division by zero: 12.0 / 0")
    assert is_behind_limit(tables, where, error)
    # The same, but in a value, or if there is no such error in the whole table.
    value = "select count(*) from (select 12 / x.k from a as x limit 1) as limited"
    assert not is_behind_limit(
        tables, value, error_at(value, "12 / x.k", "error: division by zero: 12.0 / 0")
    )
    assert not is_behind_limit(tables.replace("0", "2"), where, error)


@pytest.mark.parametrize("number, fails", [("x2.k - 1", True), ("x2.k - 5", False), ("x2.k - 2", False)])
def test_an_error_in_a_subquery_that_nobody_needs(number, fails):
    inside = f"select x2.i from a as x2 where x2.k < 2 and 12 / ({number}) > 1 and x2.i = x1.i"
    query = f"select x1.k from a as x1 where x1.k > 5 and x1.k in ({inside})"
    error = error_at(query, f"12 / ({number})", "error: division by zero: 12.0 / 0")
    with duckdb.connect() as connection:
        connection.execute(TABLES)
        assert fails_in_subquery(connection, query, error) == fails
