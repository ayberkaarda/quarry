"""Random joins and subqueries in the engine and in DuckDB.

`uv run random_joins.py SEED SECONDS` runs until the time is over and prints what
differs. With --many all queries join three to seven tables. The tests run a fixed
number of queries with a fixed seed.
"""

import random
import re
import sys
import tempfile
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from itertools import count
from pathlib import Path

import duckdb

from engine import RULES, compare, is_ordered, run, sorted_rows
from reasons import groups, is_about_values, place_of, split

COLUMNS = {"a": "integer", "b": "bigint", "d": "decimal(6,1)", "s": "varchar"}
NUMBERS = ["a", "b", "d"]
# Errors that are not about the size of a value. All others are a mistake of the engine.
EXPECTED = r"not supported: |[a-z ]+: a subquery that is used as a value gave more than one row"
TOO_MANY = "More than one row returned by a subquery"
DIVISION = re.compile(r"\b12 / (\((?:(?!12 / )[^()]|\((?:(?!12 / )[^()])*\))*\)|[\w.]+(?:\([^()]*\))?)")
TABLES = ["t1", "t2", "t3", "nothing"]
VALUES = {
    "a": ["0", "1", "2", "3"],
    "b": ["0", "1", "2", "3"],
    "d": ["0", "1", "2", "1.5"],
    "s": ["''", "'a'", "'b'", "'ab'"],
}


class Generator:
    def __init__(self, source: random.Random, many: bool = False):
        self.source = source
        self.many = many
        self.names = (f"x{number}" for number in count(1))
        # A LIMIT without an order takes the first rows, and other ones could fail.
        self.limited = many and self.chance(0.15)

    def chance(self, probability: float) -> bool:
        return self.source.random() < probability

    def table(self, name: str) -> str:
        """Few rows with nulls and duplicates, sometimes none."""

        def value(column):
            text = "null" if self.chance(0.2) else self.source.choice(VALUES[column])
            return f"cast({text} as {COLUMNS[column]}) as {column}"

        size = self.source.choice([7, 12, 20] if self.limited else [0, 1, 2, 4, 7, 12])
        rows = [f"select {', '.join(map(value, COLUMNS))}" for _ in range(max(size, 1))]
        only = "" if size else " where false"
        return f"create table {name} as {' union all '.join(rows)}{only}"

    # Every list of tables is a list of pairs: an alias and its columns.

    def column(self, tables, kinds=NUMBERS) -> str:
        choices = [f"{alias}.{name}" for alias, names in tables for name in names if name in kinds]
        return self.source.choice(choices) if choices else self.source.choice(VALUES[kinds[0]])

    def number(self, tables, outer=(), depth=1) -> str:
        roll = self.source.random()
        if depth and roll < 0.12:
            return f"({self.scalar(tables, depth - 1)})"
        if depth and roll < 0.25:
            left, right = (self.number(tables, outer, depth - 1) for _ in range(2))
            return f"({left} {self.source.choice('+-*')} {right})"
        if depth and roll < 0.27:
            return f"(12 / {self.number(tables, outer, depth - 1)})"
        if depth and roll < 0.32:
            return f"coalesce({self.number(tables, outer, depth - 1)}, {self.source.randint(0, 3)})"
        if roll < 0.36:
            return str(self.source.randint(0, 3))
        if outer and self.chance(0.3):
            return self.column(outer)
        return self.column(tables)

    def comparison(self, tables, outer=()) -> str:
        sign = self.source.choice(["=", "=", "=", "=", "<>", "<", ">="])
        if self.chance(0.04):
            return f"12 / {self.column(tables)} {sign} {self.number(outer or tables, (), 0)}"
        if self.chance(0.2):
            left = self.column(tables, ["s"])
            right = self.column(outer or tables, ["s"]) if self.chance(0.7) else "'a'"
            return f"{left} {sign} {right}"
        if outer and self.chance(0.7):
            sides = [self.column(tables), self.column(outer)]
            self.source.shuffle(sides)
            return f"{sides[0]} {sign} {sides[1]}"
        return f"{self.number(tables, outer, 0)} {sign} {self.number(tables, outer, 0)}"

    def condition(self, tables, outer=(), depth=1, queries=True) -> str:
        roll = self.source.random()
        if depth and roll < 0.2:
            parts = [self.condition(tables, outer, depth - 1, queries) for _ in range(2)]
            return f"({parts[0]} {self.source.choice(['or', 'and'])} {parts[1]})"
        if depth and roll < 0.27:
            return f"not ({self.condition(tables, outer, depth - 1, queries)})"
        if roll < 0.33:
            return f"{self.column(tables)} is {self.source.choice(['', 'not '])}null"
        if queries and depth and roll < 0.7:
            return self.subquery(tables, depth - 1)
        return self.comparison(tables, outer)

    def conditions(self, tables, outer=(), depth=1, queries=True) -> str:
        number = self.source.choice([1, 1, 2, 3])
        return " and ".join(self.condition(tables, outer, depth, queries) for _ in range(number))

    def subquery(self, tables, depth) -> str:
        roll = self.source.random()
        word = self.source.choice(["", "not "])
        if roll < 0.4:
            return f"{word}exists ({self.inner('1', tables, depth)})"
        if roll < 0.85:
            return f"{self.number(tables, (), 0)} {word}in ({self.inner(None, tables, depth)})"
        sign = self.source.choice(["=", "<", ">"])
        return f"{self.number(tables, (), 0)} {sign} ({self.scalar(tables, depth)})"

    def inner(self, item, outer, depth) -> str:
        """A query with one column that can use the columns around it."""
        tables, text = self.source_of_rows(depth)
        around = outer if self.chance(0.7) else ()
        value = item or self.number(tables, (), 0)
        if item is None and around and self.chance(0.1):
            value = self.number(tables, around, 1 if depth else 0)
        rest = f"from {text}"
        if around or self.chance(0.6):
            rest += f" where {self.conditions(tables, around, depth)}"
        query = f"select {value} {rest}"
        if self.chance(0.12):
            group = self.column(tables)
            value = self.source.choice([group, "count(*)", f"max({self.column(tables)})"])
            query = f"select {item or value} {rest} group by {group}"
            if self.chance(0.5):
                query += f" having count(*) {self.source.choice(['>', '='])} 1"
        return query

    def scalar(self, outer, depth) -> str:
        """At most one row, or an error in both engines."""
        tables, text = self.source_of_rows(depth)
        around = outer if self.chance(0.7) else ()
        value = self.number(tables, (), 0)
        call = self.source.choice(["count(*)", f"count({value})", f"sum({value})", f"min({value})", value])
        if call == value and self.chance(0.8):
            call = f"max({value})"
        elif call != value and self.chance(0.2):
            call = f"{call} + {self.column(outer) if self.chance(0.3) else 1}"
        query = f"select {call} from {text}"
        if around or self.chance(0.5):
            query += f" where {self.conditions(tables, around, depth)}"
        if call != value and self.chance(0.1):
            query += f" having count(*) > {self.source.randint(0, 2)}"
        return query

    def one_table(self, depth):
        alias = next(self.names)
        roll = self.source.random()
        if depth and roll < 0.2:
            tables, text = self.source_of_rows(depth - 1)
            column = self.column(tables)
            if self.chance(0.4):
                query = f"select {column} as a, count(*) as b from {text} group by {column}"
            else:
                query = f"select {column} as a, {self.number(tables, (), 0)} as b from {text}"
                if self.chance(0.5):
                    query += f" where {self.conditions(tables, (), depth - 1)}"
                if self.chance(0.2):
                    query += f" union all select a, b from {self.source.choice(['t1', 't2'])}"
            if self.chance(0.4):
                # Nobody may see from above that the LIMIT was reached.
                query = f"select a, b from ({query}) as q order by a, b limit {self.source.randint(0, 3)}"
                if self.chance(0.5):
                    query = f"({query}) as l union all select b, a from {self.source.choice(TABLES)}"
                    query = f"select a, b from {query}"
            return [(alias, ["a", "b"])], f"({query}) as {alias}"
        if roll < 0.3:
            return [(alias, ["a", "b"])], f"w as {alias}"
        return [(alias, list(COLUMNS))], f"{self.source.choice(TABLES)} as {alias}"

    def source_of_rows(self, depth):
        """The tables of a FROM and its text."""
        tables, text = self.one_table(depth)
        commas = joined = False
        for _ in range(self.source.choice([0, 0, 1, 1, 2]) if depth else self.chance(0.2)):
            others, other = self.one_table(depth - 1 if depth else 0)
            kind = self.source.choice(
                ["join", "join", "left join", "right join", "full join", "cross join", ","]
            )
            # DuckDB lets the ON of a join see the tables before a comma, other than the standard.
            commas = commas or (kind == "," and not joined)
            if commas:
                text, tables = f"{text}, {other}", tables + others
                continue
            joined = True
            kind = "cross join" if kind == "," else kind
            text = f"{text} {kind} {other}"
            both = tables + others
            if kind != "cross join":
                # DuckDB has no FULL JOIN with every condition, so it gets simple ones.
                if kind == "full join":
                    sides = [self.column(tables), self.column(others)]
                    if self.chance(0.3):
                        side = self.source.randrange(2)
                        sides[side] = f"12 / {sides[side]}"
                    condition = " = ".join(sides)
                else:
                    condition = self.conditions(both, (), 1, queries=False)
                    if self.chance(0.7):
                        condition = f"{self.column(tables)} = {self.column(others)} and {condition}"
                text += f" on {condition}"
            tables = both
        return tables, text

    def many_tables(self) -> str:
        """Three to seven tables whose joins can run in many orders."""
        aliases = [next(self.names) for _ in range(3 if self.limited else self.source.randint(3, 7))]
        tables = []
        inner, where = [], []
        text = ""
        for alias in aliases:
            name = self.source.choice(TABLES[:3] if self.chance(0.95) else TABLES)
            own = [(alias, list(COLUMNS))]
            roll = self.source.random()
            other = f"{name} as {alias}"
            if roll < 0.12:
                other = f"(select a, max(b) as b from {name} group by a) as {alias}"
                own = [(alias, ["a", "b"])]
            if not tables:
                tables, text = own, other
                continue
            condition = f"{self.column(tables)} = {self.column(own)}"
            if self.chance(0.25):
                extra = self.condition(tables + own, (), 1, queries=False)
                condition += f" and {extra}"
            if self.chance(0.3):
                kind = self.source.choice(["left join", "left join", "right join", "full join"])
                if kind == "full join":
                    condition = f"{self.column(tables)} = {self.column(own)}"
                text += f" {kind} {other} on {condition}"
            else:
                inner.append(alias)
                text += f" cross join {other}"
                if self.chance(0.95):
                    where.append(condition)
            tables = tables + own
        # Most queries with more conditions have no rows, and then a LIMIT says nothing.
        for _ in range(0 if self.limited else self.source.choice([0, 1, 1, 2, 3])):
            roll = self.source.random()
            if roll < 0.45:
                where.append(self.subquery(tables, 1))
            elif roll < 0.55:
                where.append(f"12 / {self.column(tables)} > {self.source.randint(0, 9)}")
            else:
                where.append(self.condition(tables, (), 1, queries=False))
        self.source.shuffle(where)
        items = [self.column(tables) for _ in range(3)]
        if not self.limited and self.chance(0.3):
            items = ["count(*)", f"sum({self.column(tables)})", f"min({self.column(tables)})"]
        elif self.chance(0.2):
            items.append(self.condition(tables, (), 2))
        query = f"select {', '.join(items)} from {text}"
        if where:
            query += f" where {' and '.join(where)}"
        # An unordered LIMIT may give other rows, but always as many, and never an error that the
        # query as written does not have.
        if self.limited:
            query = (
                f"select count(*) from ({self.failing(query, items[0])} limit {self.source.randint(1, 2)})"
            )
            query += " as limited"
        return query

    def failing(self, query: str, item: str) -> str:
        """Perhaps with a step above the joins that fails for some rows or groups."""
        roll = self.source.random()
        number = self.source.randint(0, 3)
        if roll < 0.5:
            return query.replace(item, f"12 / ({item} - {number})", 1)
        if roll < 0.8:
            groups = query.replace(item, f"{item} as v", 1)
            return f"select 12 / (coalesce(v, 1) - {number}) from ({groups}) as grouped group by v"
        return query

    def query(self) -> str:
        if self.many:
            return self.with_table(self.many_tables())
        tables, text = self.source_of_rows(2)
        roll = self.source.random()
        if roll < 0.12 and len(tables) == 1:
            # USING with all kinds of joins.
            alias = tables[0][0]
            kind = self.source.choice(["join", "left join", "right join", "full join"])
            other = self.source.choice(["t1", "t2", "t3"])
            names = self.source.choice(["a", "b", "a, b", "d"])
            if "d" in tables[0][1] or names != "d":
                query = f"select *, {alias}.a as p, y.a as q from {text} {kind} {other} as y using ({names})"
                return self.with_table(query)
        where = f" where {self.conditions(tables, (), 2)}" if self.chance(0.75) else ""
        if roll < 0.35:
            group = self.column(tables)
            calls = f"count(*), sum({self.number(tables)}), min({self.column(tables)})"
            query = f"select {group}, {calls} from {text}{where} group by {group}"
            if self.chance(0.4):
                query += f" having count(*) > ({self.scalar([], 1)})"
            return self.with_table(query)
        items = [self.number(tables, (), 2) for _ in range(self.source.randint(1, 3))]
        if self.chance(0.25):
            items.append(f"{self.condition(tables, (), 2)}")
        if self.chance(0.2):
            items.append(self.column(tables, ["s"]))
        distinct = "distinct " if self.chance(0.1) else ""
        query = f"select {distinct}{', '.join(items)} from {text}{where}"
        if self.chance(0.25):
            places = ", ".join(str(number + 1) for number in range(len(items)))
            query += f" order by {places} limit {self.source.randint(0, 6)}"
            if self.chance(0.3):
                query += f" offset {self.source.randint(0, 3)}"
        return self.with_table(query)

    def with_table(self, query: str) -> str:
        if "w as x" not in query:
            return query
        inner = self.source.choice(
            [
                "select a, b from t1",
                "select a, count(*) from t2 group by a",
                "select x.a, y.b from t1 as x join t2 as y on x.b = y.b",
            ]
        )
        return f"with w(a, b) as ({inner}) {query}"


def attempt(text: str, stored: bool = False, **options) -> dict | str:
    """The rows of the last statement or the message of the error. Perhaps with all tables in a file."""
    with tempfile.TemporaryDirectory() as folder:
        try:
            return run(text, file=Path(folder) / "t.qry" if stored else None, **options)[-1]
        except RuntimeError as error:
            return str(error)


def agree(ours: dict | str, other: dict | str, query: str, free: bool) -> bool:
    """Two errors can be met in another order. If `free`, only the other plan may have an error."""
    if isinstance(ours, str) or isinstance(other, str):
        return isinstance(other, str) and (isinstance(ours, str) or free)
    return ours == other if is_ordered(query) else sorted_rows(ours) == sorted_rows(other)


def other_plans(source: random.Random, setup: str, query: str, many: bool):
    """Other ways to run the query, and whether they may have an error that the best plan does not have."""
    without = source.choice([(), RULES, (source.choice(RULES),)])
    statistics = source.choice(["real", "none", "wrong"])
    # All pairs of seven tables one by one would take minutes.
    vector_size = 100 if many and {"move-conditions", "join-order"} & set(without) else source.choice([1, 3])
    # A rule can take away the rows that cause an error.
    yield {"without": without, "statistics": statistics, "vector_size": vector_size}, True
    if not many:
        return
    listed = attempt(f"{setup}explain (orders) {query};\n")
    if isinstance(listed, dict) and listed["rows"]:
        order = source.choice(listed["rows"])[1]
        yield {"orders": [order]}, True


def same_with_threads(source: random.Random, text: str, ours: dict | str, query: str, limited: bool):
    """What goes wrong if many threads run the query, perhaps with little memory, or nothing."""
    cut = {
        "vector_size": 1 if limited else source.choice([1, 3, 2048]),
        "morsel_rows": source.choice([1, 2, 5]),
        "stored": source.random() < 0.3,
    }
    one = attempt(text, threads=1, **cut)
    many = attempt(text, threads=source.choice([2, 3, 8]), **cut)
    # Everything is the same: the order of the rows and the text of an error.
    if one != many:
        return f"{cut}\n{one}\n{many}"
    if not agree(ours, one, query, False):
        return f"{cut}\n{ours}\n{one}"
    cut["memory"] = source.choice(["3KB", "6KB", "12KB", "30KB"])
    little = attempt(text, threads=source.choice([1, 3, 8]), **cut)
    if isinstance(little, str) and little.startswith("out of memory"):
        return None
    # Another one of several errors can come first.
    if little != one and not (isinstance(little, str) and isinstance(one, str)):
        if (
            limited
            and isinstance(little, str)
            and is_behind_limit(text.removesuffix(f"{query};\n"), query, little)
        ):
            return None
        return f"{cut}\n{one}\n{little}"
    return None


def check(seed: int, number: int, many: bool = False) -> tuple[str, str]:
    """What came out, and the statements with the difference if there is one."""
    source = random.Random(f"{seed} {number}{' many' if many else ''}")
    generator = Generator(source, many)
    setup = [generator.table(name) for name in ("t1", "t2", "t3")]
    setup.append("create table nothing as select * from t1 where false")
    query = generator.query()
    tables = "".join(f"{statement};\n" for statement in setup)
    text = f"{tables}{query};\n"
    # Which rows come first only matters if the steps do not see all rows at once.
    size = 1 if generator.limited else 2048
    ours = attempt(text, vector_size=size)
    written = attempt(text, vector_size=size, without=RULES)
    for result in (ours, written):
        if isinstance(result, str) and not re.match(EXPECTED, result) and not is_about_values(result):
            return "an error that is not about values", f"{text}{result}"
    # No rule may cause an error that the query as it is written does not have.
    if not agree(ours, written, query, True):
        return "the rules change the result", f"{text}{ours}\n{written}"
    for options, free in other_plans(source, tables, query, many):
        if generator.limited:
            options["vector_size"] = size
        other = attempt(text, stored=source.random() < 0.5, **options)
        if isinstance(other, str) and not isinstance(written, str):
            return "a plan has an error of its own", f"{text}{options}\n{other}"
        if not agree(ours, other, query, free):
            return "the engine disagrees with itself", f"{text}{ours}\n{options} {other}"
    if problem := same_with_threads(source, text, ours, query, generator.limited):
        return "threads or memory change the result", f"{text}{problem}"
    if isinstance(ours, str) and ours.startswith("not supported"):
        return "not supported", f"{query}\n{ours}"
    with duckdb.connect(config={"threads": 1}) as connection:
        for statement in setup:
            connection.execute(statement)
        try:
            connection.execute(query).fetchall()
        except duckdb.NotImplementedException as error:
            return "not in DuckDB", f"{query}\n{error}"
        except duckdb.InternalException as error:
            return is_right_without_optimiser(connection, query, ours), f"{text}{ours}\n{error}"
        except (duckdb.ParserException, duckdb.BinderException) as error:
            return "DuckDB does not take the query", f"{text}{error}"
        except duckdb.Error as error:
            if isinstance(ours, str) and is_confirmed(connection, query, ours):
                return "error in both", f"{query}\n{ours}"
            if isinstance(ours, str):
                return "an error that DuckDB does not confirm", f"{text}{ours}\n{error}"
            many_rows = TOO_MANY in str(error)
            if many_rows and is_right_with_any_row(connection, query, ours):
                return "too many rows matter only in one", f"{query}\n{error}"
            return "error only in DuckDB", f"{text}{error}"
        if isinstance(ours, str):
            if "gave more than one row" in ours and fails_alone(connection, query, ours, has_too_many_rows):
                return "too many rows matter only in one", f"{query}\n{ours}"
            if "division by zero" in ours and divides_by_zero(connection, query):
                return "division by zero", f"{query}\n{ours}"
            if "division by zero" in ours and fails_alone(connection, query, ours):
                return "division by zero in rows that nobody needs", f"{query}\n{ours}"
            return "error only in the engine", f"{text}{ours}"
        try:
            compare(ours, connection, query)
        except AssertionError as error:
            # Its optimizer is wrong now and then. Without it the answer has to be the same.
            connection.execute("pragma disable_optimizer")
            try:
                compare(ours, connection, query)
            except AssertionError:
                return "different", f"{text}{error}"
            return "DuckDB disagrees with itself", f"{text}{error}"
    return "same", ""


def without_limit(query: str) -> str:
    return re.sub(r" limit \d+\) as limited\b", ") as limited", query)


def is_behind_limit(tables: str, query: str, error: str) -> bool:
    """Whether a condition fails for a row that the LIMIT may not have needed. Values never may."""
    everything = attempt(f"{tables}{without_limit(query)};", threads=1)
    place = place_of(error, query)
    values = re.search(r"select count\(\*\) from \(select .*? from ", query)
    if not isinstance(everything, str) or not is_about_values(error) or not place or not values:
        return False
    return everything.splitlines()[0] == error.splitlines()[0] and place[0] >= values.end()


def fails_alone(connection, query: str, error: str, fails=None) -> bool:
    """Whether the part with the error divides by zero, or has another problem, without what is around it.

    The engine computes a subquery completely, also for no row around it. And it computes the keys of a
    join for all rows that come to it, also if a later join or a condition leaves out all of them."""
    fails = fails or divides_by_zero
    place = place_of(error, query)
    if place is None:
        return False
    head = query[: query.index(") select ") + 2] if query.startswith("with ") else ""
    around = [group for group in groups(query, *place) if query.startswith("select ", group[0])]
    begin, end = around[0] if around else (len(head), len(query))
    if begin < len(head):
        head = ""
    parts = split(query[begin:end], "from")
    if len(parts) != 2:
        return False
    rows, *conditions = split(parts[1], "where")
    before = query[begin : place[0]]
    inside = place[1] - begin - query[begin:end].index(rows)
    if inside > 0 and len(split(before, "where")) == 1:
        # In a join: without the joins after this one, and without WHERE.
        after = split(rows[inside:], "join")[0] if " join " in rows[inside:] else rows[inside:]
        text = rows[:inside] + re.sub(r" (cross|left|right|full|inner)$", "", after.rstrip())
        return fails(connection, f"{head}select count(*) from {text}")
    # In a value or a condition: without the conditions on the rows around the subquery, and those after it.
    own = set(re.findall(r"\bas (\w+)", rows))
    failing = query[slice(*place)]
    kept = []
    for part in conditions_of(split(conditions[0], "group|order")[0]) if conditions else []:
        if failing in part and len(split(before, "from")) > 1:
            break
        if set(re.findall(r"\b(x\d+)\.", part)) <= own | set(re.findall(r"\bas (x\d+)", part)):
            kept.append(part)
    where = f" where {' and '.join(kept)}" if kept else ""
    return fails(connection, f"{head}select {failing} from {rows}{where}")


def conditions_of(text: str) -> list[str]:
    """The conditions that all have to be true, also those of an AND in parentheses."""
    parts = split(text, "and")
    if len(parts) > 1:
        return [each for part in parts for each in conditions_of(part)]
    inside = text.strip()
    if inside.startswith("(") and groups(inside, 1, 1)[0] == (1, len(inside) - 1):
        found = split(inside[1:-1], "and")
        if len(found) > 1:
            return conditions_of(inside[1:-1])
    return [text]


def has_too_many_rows(connection, query: str) -> bool:
    try:
        connection.execute(query).fetchall()
    except duckdb.Error as error:
        return TOO_MANY in str(error)
    return False


def is_confirmed(connection, query: str, error: str) -> bool:
    """Whether the part of the query that an error names has this error in DuckDB too."""
    if "division by zero" in error:
        return divides_by_zero(connection, query) or fails_alone(connection, query, error)
    return has_too_many_rows(connection, query) or fails_alone(connection, query, error, has_too_many_rows)


def is_right_with_any_row(connection, query: str, ours: dict) -> bool:
    """Whether the value of a subquery with too many rows does not matter, so that no row needs it."""
    connection.execute("set scalar_subquery_error_on_multiple_rows = false")
    try:
        compare(ours, connection, query)
    except (AssertionError, duckdb.Error):
        return False
    return True


def divides_by_zero(connection, query: str) -> bool:
    """Whether DuckDB also comes to a division by zero, if it is told that this is an error."""
    if "12 / " not in query:
        return False
    text, number = query, 1
    while number:
        # From the inside out. The other sign keeps what is done from being found again.
        text, number = DIVISION.subn(r"case when \1 = 0 then error('zero') else 12 // \1 end", text)
    text = text.replace("12 // ", "12 / ")
    # A LIMIT without an order may take any rows, and DuckDB takes others. Its count does not need the values.
    if (everything := without_limit(text)) != text:
        text = everything.replace("select count(*) from (", "select * from (", 1)
    # The other error that these queries can have must not come first.
    connection.execute("set scalar_subquery_error_on_multiple_rows = false")
    found = False
    for step in ("", "pragma disable_optimizer"):
        try:
            if step:
                connection.execute(step)
            connection.execute(text).fetchall()
        except duckdb.Error as error:
            found = found or str(error).endswith("Error: zero")
    connection.execute("set scalar_subquery_error_on_multiple_rows = true")
    return found


def is_right_without_optimiser(connection, query: str, ours: dict | str) -> str:
    """What to say of an internal error of DuckDB."""
    if isinstance(ours, str):
        return "DuckDB is broken, and an error in the engine"
    connection.execute("pragma disable_optimizer")
    try:
        compare(ours, connection, query)
    except (AssertionError, duckdb.Error):
        return "DuckDB is broken, so nothing to compare"
    return "DuckDB is broken with its optimiser, and the same without it"


GOOD = {
    "same",
    "not supported",
    "not in DuckDB",
    "error in both",
    # Which rows need the value of a subquery differs. See docs/sql/README.md.
    "too many rows matter only in one",
    "division by zero in rows that nobody needs",
    "division by zero",  # infinity or NaN in DuckDB
    "DuckDB is broken with its optimiser, and the same without it",
    "DuckDB disagrees with itself",
}


def check_many(seed: int, numbers, many: bool = False) -> list[tuple[str, str]]:
    with ThreadPoolExecutor(8) as pool:
        return list(pool.map(lambda number: check(seed, number, many), numbers))


def main() -> int:
    seed, seconds = int(sys.argv[1]), float(sys.argv[2])
    end = time.monotonic() + seconds
    counts: Counter[str] = Counter()
    step = 200
    for begin in count(0, step):
        if time.monotonic() > end:
            break
        for kind, text in check_many(seed, range(begin, begin + step), "--many" in sys.argv):
            counts[kind] += 1
            if kind not in GOOD or (kind != "same" and "-v" in sys.argv):
                print(f"-- {kind}\n{text}\n", flush=True)
    print(dict(counts))
    return 0 if set(counts) <= GOOD else 1


if __name__ == "__main__":
    sys.exit(main())
