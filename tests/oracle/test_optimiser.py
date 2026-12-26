"""What the optimiser decides may change the time of a query and nothing else."""

import json
import random
import subprocess
import sys

import pytest
from jsonschema import Draft202012Validator

from engine import QUERIES, ROOT, RULES, TPCH_QUERIES, binary, compare, run
from plans import PLANS, plan
from random_joins import GOOD, Generator, check_many

SCHEMA = json.loads((ROOT / "schema" / "plan.schema.json").read_text(encoding="utf-8"))


def text_of(query: str) -> str:
    return (QUERIES / f"{query}.sql").read_text(encoding="utf-8")


def documents(statements: str, *arguments) -> list[dict]:
    """What EXPLAIN with FORMAT JSON gives, checked against the schema."""
    done = subprocess.run(
        [binary(), *arguments], input=statements, capture_output=True, encoding="utf-8", timeout=100
    )
    assert not done.stderr
    found = [json.loads(line) for line in done.stdout.splitlines() if line.startswith("{")]
    validator = Draft202012Validator(SCHEMA)
    for document in found:
        errors = [f"{error.json_path}: {error.message}" for error in validator.iter_errors(document)]
        assert not errors, errors[:5]
    return found


def test_schema():
    Draft202012Validator.check_schema(SCHEMA)


def test_types_are_up_to_date():
    done = subprocess.run(
        [sys.executable, ROOT / "scripts" / "plan_types.py", "--check"], capture_output=True, encoding="utf-8"
    )
    assert done.returncode == 0, done.stderr


@pytest.mark.parametrize("query", TPCH_QUERIES)
@pytest.mark.parametrize("rule", RULES)
def test_without_rule(tpch, query, rule):
    connection, _, file = tpch
    compare(run(text_of(query), without=[rule], file=file)[-1], connection, text_of(query))


@pytest.mark.parametrize("query", TPCH_QUERIES)
@pytest.mark.parametrize("statistics", ["none", "wrong"])
def test_statistics(tpch, query, statistics):
    connection, _, file = tpch
    compare(run(text_of(query), statistics=statistics, file=file)[-1], connection, text_of(query))


@pytest.mark.parametrize("query", TPCH_QUERIES)
def test_listed_orders(tpch, query):
    """The dearest order that the log lists for each group of joins, and one in the middle."""
    connection, _, file = tpch
    groups: dict[int, list[str]] = {}
    for number, order, *_ in run(f"explain (orders) {text_of(query)}", file=file)[-1]["rows"]:
        groups.setdefault(number, []).append(order)
    for place in (0.5, 1):
        orders = [listed[int((len(listed) - 1) * place)] for listed in groups.values()]
        compare(run(text_of(query), orders=orders, file=file)[-1], connection, text_of(query))


@pytest.mark.parametrize("query", TPCH_QUERIES)
def test_document(tpch, query):
    _, _, file = tpch
    text = text_of(query)
    planned, ran = documents(f"explain (format json) {text}\nexplain (analyze, format json) {text}", file)
    assert planned["measured"] is None
    assert all(step["actual"] is None for step in planned["steps"])
    assert ran["measured"]["milliseconds"] > 0
    assert [step["text"] for step in planned["steps"]] == [step["text"] for step in ran["steps"]]
    for step in ran["steps"]:
        inputs = [other for other in ran["steps"] if other["parent"] == step["id"]]
        assert [other["actual"]["rows"] for other in inputs] == step["actual"]["inputRows"]
        assert step["qError"] >= 1
    for joins in ran["decisions"]["joins"]:
        assert [order["chosen"] for order in joins["orders"]].count(True) == 1
        assert [order["written"] for order in joins["orders"]].count(True) == 1
        assert all(order["reason"] for order in joins["orders"])
    for rule in ran["decisions"]["rules"]:
        assert (rule["before"] is not None) == bool(rule["changes"])


def test_random_documents():
    for number in range(60):
        source = random.Random(f"3 {number}")
        generator = Generator(source, many=number % 2 == 0)
        setup = [generator.table(name) for name in ("t1", "t2", "t3")]
        setup.append("create table nothing as select * from t1 where false")
        statements = "".join(f"{statement};\n" for statement in setup)
        query = generator.query()
        try:
            run(f"{statements}{query};")
        except RuntimeError:
            continue
        rules = [part for rule in source.sample(RULES, source.randint(0, 2)) for part in ("--without", rule)]
        found = documents(
            f"{statements}explain (format json) {query};\nexplain (analyze, format json) {query};", *rules
        )
        assert len(found) == 2


@pytest.mark.parametrize("query", TPCH_QUERIES)
def test_plan(tpch, query):
    """`just plans` writes the new ones."""
    _, _, file = tpch
    assert plan(query, file) == (PLANS / f"{query}.txt").read_text(encoding="utf-8")


def test_random_joins_of_many_tables():
    """`uv run random_joins.py SEED SECONDS --many` runs more of them."""
    results = check_many(1, range(200), many=True)
    wrong = [f"{kind}\n{text}" for kind, text in results if kind not in GOOD]
    assert not wrong, "\n\n".join(wrong)
    assert sum(kind == "same" for kind, _ in results) > 150
