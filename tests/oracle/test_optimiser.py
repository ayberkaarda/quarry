"""What the optimiser decides may change the time of a query and nothing else."""

import json
import math
import random
import subprocess
import sys
from itertools import pairwise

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
    rules_off = {rule for option, rule in pairwise(map(str, arguments)) if option == "--without"}
    validator = Draft202012Validator(SCHEMA)
    for document in found:
        errors = [f"{error.json_path}: {error.message}" for error in validator.iter_errors(document)]
        assert not errors, errors[:5]
        check_decisions(document, rules_off)
        check_steps(document)
    return found


def check_decisions(document: dict, rules_off: set[str]) -> None:
    """What has to be true for every query."""
    assert set(document["settings"]["disabledRules"]) == rules_off
    for rule in document["decisions"]["rules"]:
        assert (rule["before"] is not None) == (rule["after"] is not None) == bool(rule["changes"]), rule[
            "name"
        ]
    # Without the other rule conditions stay above the joins, and their tables count as smaller afterwards.
    if rules_off & {"join-order", "move-conditions"}:
        return
    chosen = [
        order for joins in document["decisions"]["joins"] for order in joins["orders"] if order["chosen"]
    ]
    steps = [step for step in document["steps"] if "join" in step["operation"]]
    log = sum(order["milliseconds"] for order in chosen)
    plan = sum(step["estimate"]["milliseconds"] for step in steps)
    assert math.isclose(log, plan, rel_tol=1e-5), document["query"]


def check_steps(document: dict) -> None:
    """What a reader of the steps relies on."""
    steps = document["steps"]
    for step in steps:
        inputs = [other for other in steps if other["parent"] == step["id"]]
        is_join = step["operation"].endswith("join")
        assert [other["side"] for other in inputs] == (["left", "right"] if is_join else [None] * len(inputs))
        assert (step["table"] is not None) == (step["operation"] == "scan")
        assert (step["limit"] is not None) == (step["operation"] == "limit" or ", top " in step["text"])
        if step["actual"] is None:
            continue
        # Nothing but a LIMIT above a step ends it early.
        above = step
        while above["parent"] is not None and above["operation"] != "limit":
            above = steps[above["parent"]]
        assert step["actual"]["ending"] == "complete" or above["operation"] == "limit", step["text"]


def test_endings_with_many_threads(tpch):
    """A LIMIT ends the same steps, whoever reads the rows."""
    _, _, file = tpch
    query = "select * from lineitem join orders on l_orderkey = o_orderkey limit 10"
    found = set()
    for threads in (1, 2, 8):
        [document] = documents(f"explain (analyze, format json) {query}", file, "--threads", str(threads))
        found.add(tuple((step["operation"], step["actual"]["ending"]) for step in document["steps"]))
    [steps] = found
    assert steps[-3:] == (("inner join", "stopped"), ("scan", "stopped"), ("scan", "complete"))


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


def test_random_documents():
    for number in range(150):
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


@pytest.mark.parametrize("statistics", ["real", "none", "wrong"])
def test_statistics_in_document(statistics):
    found = documents("explain (format json) select 1;", "--statistics", statistics)
    assert found[0]["settings"]["statistics"] == statistics


def test_random_joins_of_many_tables():
    """`uv run random_joins.py SEED SECONDS --many` runs more of them."""
    results = check_many(1, range(200), many=True)
    wrong = [f"{kind}\n{text}" for kind, text in results if kind not in GOOD]
    assert not wrong, "\n\n".join(wrong)
    assert sum(kind == "same" for kind, _ in results) > 150
