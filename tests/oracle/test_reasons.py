"""The random comparison accepts some differences from DuckDB. These are none of them."""

import duckdb
import pytest

from random_joins import divides_by_zero, fails_alone, is_behind_limit, is_right_with_any_row
from random_queries import GOOD, compare_with
from reasons import Reasons, says_nonsense

TABLES = """create table a as select 1 as k, 2147483647 as i union all select 2, 5;
create table b as select 1 as k, 7 as i union all select 3, 2147483647;"""


def kind_of(query: str, ours, conditions: list[str], where: str = "") -> str:
    parts = {
        "rows": f"a as x join b as y on {' and '.join(conditions)}" if conditions else "a as x",
        "word": "join" if conditions else "",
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
        assert fails_alone(connection, query, error) == fails


def test_an_error_in_a_join_before_an_empty_one():
    rows = "a as x1 join b as x2 on 12 / (x1.k - 1) = x2.k"
    query = f"select x1.k from {rows} cross join (select k from a where false) as x3 where x3.k > 1"
    error = error_at(query, "12 / (x1.k - 1)", "error: division by zero: 12.0 / 0")
    with duckdb.connect() as connection:
        connection.execute(TABLES)
        assert fails_alone(connection, query, error)
        assert not fails_alone(connection, query.replace("- 1", "- 5"), error.replace("- 1", "- 5"))


def test_a_subquery_with_too_many_rows():
    query = "select x1.k from a as x1 where x1.k > {} and x1.k <= (select x2.k from a as x2)"
    ours = {"columns": [{"name": "k", "type": "INTEGER"}], "rows": []}
    with duckdb.connect() as connection:
        connection.execute(TABLES)
        assert is_right_with_any_row(connection, query.format(5), ours)
        assert not is_right_with_any_row(connection, query.format(0), ours)


def typed(types: list[str], *rows: list) -> dict:
    return {
        "columns": [{"name": f"c{number}", "type": name} for number, name in enumerate(types)],
        "rows": [list(row) for row in rows],
    }


def test_other_digits_need_the_same_rows_values_and_order():
    query = "select cast(1 as decimal(38,2)) as c0, x.k as c1 from a as x"
    types = ["DECIMAL(38,1)", "INTEGER"]
    assert kind_of(query, typed(types, ["1.0", 1], ["1.0", 2]), []) == "another type of a wide decimal"
    assert kind_of(query, typed(types, ["1.0", 999]), []) == "different"
    assert kind_of(query, typed(types, ["1.0", 1], ["1.0", 999]), []) == "different"
    assert kind_of(query, typed(types, ["1.0", 1]), []) == "different"
    assert kind_of(query, typed(types, ["1.1", 1], ["1.0", 2]), []) == "different"
    ordered = f"{query} order by 2 desc nulls first, 1"
    assert kind_of(ordered, typed(types, ["1.0", 2], ["1.0", 1]), []) == "another type of a wide decimal"
    assert kind_of(ordered, typed(types, ["1.0", 1], ["1.0", 2]), []) == "different"


def test_a_double_that_is_null_is_no_bigint():
    query = "select cast(null as double) as c0 from a as x"
    assert kind_of(query, typed(["BIGINT"], [None], [None]), []) == "different"
    query = (
        "select cast(null as double) as c0, extract(year from cast(null as date)) as c1 from a as x limit 1"
    )
    assert kind_of(query, typed(["BIGINT", "BIGINT"], [None, None]), []) == "different"


def test_a_product_that_fits_has_to_be_right():
    query = "select (cast(-2147483648 as bigint) * cast(4294967296 as bigint)) as c0 from a as x"
    right = typed(["BIGINT"], [-(2**63)], [-(2**63)])
    # DuckDB for Windows refuses this product, and DuckDB for Linux computes it.
    try:
        duckdb.execute("select cast(-2147483648 as bigint) * cast(4294967296 as bigint)").fetchall()
        kind = "same"
    except duckdb.OutOfRangeException:
        kind = "error only in DuckDB, for a product that fits"
    assert kind_of(query, right, []) == kind
    assert kind_of(query, typed(["BIGINT"], [0], [0]), []) not in GOOD
    assert kind_of(query, typed(["BIGINT"], [-(2**63)]), []) not in GOOD


def test_another_error_beside_the_same_null():
    query = "select (cast(null as integer) + ((x.i + 1) + (x.k + 1))) as c0 from a as x"
    message = "overflow: 2147483647 + 1 does not fit in INTEGER"
    assert (
        kind_of(query, error_at(query, "x.i + 1", message), []) == "error only in the engine, beside a null"
    )
    assert kind_of(query, error_at(query, "x.k + 1", message), []) not in GOOD


@pytest.mark.parametrize(
    "text, message, confirmed",
    [
        ("x.i + 1", "overflow: 2147483647 + 1 does not fit in INTEGER", True),
        ("x.i + 1", "overflow: 5 + 1 does not fit in INTEGER", False),
        ("x.k + 1", "overflow: 2147483647 + 1 does not fit in INTEGER", False),
        ("7 / (x.k - 1)", "error: division by zero: 7.0 / 0", True),
        ("7 / (x.k - 9)", "error: division by zero: 7.0 / 0", False),
    ],
)
def test_an_error_in_both(text, message, confirmed):
    """An error of DuckDB does not excuse any error of the engine."""
    query = (
        "select (x.i + 1) as c0, (x.k + 1) as c1, (7 / (x.k - 1)) as c2, (7 / (x.k - 9)) as c3 from a as x"
    )
    parts = {"rows": "a as x", "word": "", "conditions": [], "where": ""}
    with duckdb.connect() as connection:
        connection.execute(TABLES)
        assert Reasons(connection, query, parts).has_error(error_at(query, text, message)) == confirmed


def test_messages_with_numbers_that_fit():
    for text in ("7 + 1 does not fit in INTEGER", "-(5) does not fit in BIGINT",
                 "abs(-3) does not fit in INTEGER", "99.994 does not fit in DECIMAL(4,2)",
                 "1e+15 does not fit in DECIMAL(38,2)"):  # fmt: skip
        assert says_nonsense(f"overflow: {text}\n")
    for text in ("-(-2147483648) does not fit in INTEGER", "99.995 does not fit in DECIMAL(4,2)",
                 "-9223372036854775808 * -1 does not fit in BIGINT"):  # fmt: skip
        assert not says_nonsense(f"overflow: {text}\n")
