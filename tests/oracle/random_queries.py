"""Random expressions of all types, in the engine and in DuckDB.

`uv run random_queries.py SEED SECONDS` runs until the time is over and prints what differs. A query
runs with one thread and with several, with little memory, from a file, and without the rules of the
planner. The tests run a fixed number of queries with a fixed seed. random_joins.py has more joins and
subqueries, and random_memory.py more memory.
"""

import random
import re
import sys
import tempfile
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from decimal import ROUND_HALF_UP, Decimal, localcontext
from functools import partial
from itertools import count, pairwise
from pathlib import Path

import duckdb

from engine import RULES, as_actual, as_expected, compare, expected_type, is_ordered, run, same, sort_key
from reasons import MEMORY, Reasons, is_about_values, is_wrong, with_large_products

COLUMNS = {
    "i": "INTEGER",
    "k": "INTEGER",
    "b": "BIGINT",
    "d": "DECIMAL(9,2)",
    "e": "DECIMAL(30,6)",
    "f": "DOUBLE",
    "t": "DATE",
    "m": "TIMESTAMP",
    "s": "VARCHAR",
    "u": "VARCHAR",
    "o": "BOOLEAN",
}
KINDS = ["INTEGER", "BIGINT", "DECIMAL", "DOUBLE", "DATE", "TIMESTAMP", "VARCHAR", "BOOLEAN"]
NUMBERS = KINDS[:4]
# The ends of the ranges, and what lies on the two sides of a rounding.
VALUES = {
    "INTEGER": ["0", "1", "-1", "7", "100", "-2147483647", "2147483647", "46341"],
    "BIGINT": ["0", "1", "-3", "2147483648", "-9223372036854775808", "9223372036854775807", "4294967296"],
    "DECIMAL": ["0.00", "0.01", "-0.50", "1.50", "2.50", "9999999.99", "-9999999.99", "12.34"],
    "DOUBLE": ["0.0", "-0.5", "1.5", "2.5", "1e-3", "123456.789", "1e15", "-7.25"],
    "DATE": [
        "0001-01-01",
        "1899-12-31",
        "1970-01-01",
        "2024-02-29",
        "2026-12-31",
        "2100-03-01",
        "9999-12-31",
    ],
    "TIMESTAMP": [
        "1969-12-31 23:59:59.999999",
        "2024-02-29 12:30:00",
        "2026-01-31 00:00:00",
        "0001-01-01 00:00:00",
    ],
    "VARCHAR": ["", "a", "A", "ab", "%", "_", "a%b", "  a ", "zebra", "a rather long text", "0", "12"],
    "BOOLEAN": ["true", "false"],
}
UNICODE = ["é", "naïve", "日本", "a🙂b", "ß"]
COMPARISONS = ["=", "<>", "<", "<=", ">", ">="]


class Generator:
    def __init__(self, source: random.Random, folder: Path):
        self.source = source
        self.folder = folder
        self.parts: dict = {}  # of the query, for `Reasons`
        self.rounds = False  # a sum has last digits that depend on the order of the rows

    def chance(self, probability: float) -> bool:
        return self.source.random() < probability

    def value(self, column: str, kind: str) -> str:
        source = self.source
        kind = kind.split("(")[0]
        if column == "k":
            return str(source.randrange(6))
        if kind == "INTEGER" and self.chance(0.02):
            return "-2147483648"  # as a constant it is a BIGINT in DuckDB
        if column == "u" and self.chance(0.6):
            return source.choice(UNICODE)
        if self.chance(0.4):
            return source.choice(VALUES[kind])
        if kind in ("INTEGER", "BIGINT"):
            return str(source.randint(-50, 50))
        if kind == "DECIMAL":
            return f"{source.randint(-9999, 9999) / 100:.2f}"
        if kind == "DOUBLE":
            return str(source.randint(-999, 999) / 8)
        if kind in ("DATE", "TIMESTAMP"):
            day = f"{source.randint(1960, 2040)}-{source.randint(1, 12):02}-{source.randint(1, 28):02}"
            return (
                day if kind == "DATE" else f"{day} {source.randrange(24):02}:{source.randrange(60):02}:07.5"
            )
        return source.choice(VALUES[kind])

    def table(self, name: str) -> str:
        size = self.source.choice([0, 1, 5, 30, 30, 200] + [2500] * (name == "a"))
        nulls = self.source.choice([0, 0.1, 0.5])
        path = self.folder / f"{name}.csv"
        with path.open("w", encoding="utf-8", newline="") as file:
            file.write(",".join(COLUMNS) + "\n")
            for _ in range(size):
                fields = []
                for column, kind in COLUMNS.items():
                    text = "" if self.chance(nulls) else self.value(column, kind) or '""'
                    fields.append(text)
                file.write(",".join(fields) + "\n")
        columns = ", ".join(f"{column} {kind}" for column, kind in COLUMNS.items())
        return (
            f"create table {name} ({columns});\n"
            f"copy {name} from '{path.as_posix()}' (header, delimiter ',');\n"
        )

    # An expression is made for a kind and the tables that it can use.

    def column(self, kind: str, tables: list[str]) -> str:
        names = [name for name, of in COLUMNS.items() if of.split("(")[0] == kind]
        return f"{self.source.choice(tables)}.{self.source.choice(names)}"

    def constant(self, kind: str) -> str:
        text = self.source.choice(VALUES[kind])
        if self.chance(0.08) and kind not in (
            "DATE",
            "TIMESTAMP",
        ):  # the year of a null is a DOUBLE in DuckDB
            return f"cast(null as {'DECIMAL(9,2)' if kind == 'DECIMAL' else kind})"
        if kind in ("DATE", "TIMESTAMP"):
            return f"{kind.lower()} '{text}'"
        if kind == "VARCHAR":
            return f"'{text}'"
        if kind == "DOUBLE":
            return f"cast({text} as double)"
        if kind == "BIGINT":
            return f"cast('{text}' as bigint)"
        return f"({text})" if text.startswith("-") else text

    def expression(self, kind: str, tables: list[str], depth: int) -> str:
        source = self.source
        if depth <= 0 or self.chance(0.15):
            return self.column(kind, tables) if self.chance(0.75) else self.constant(kind)
        make = partial(self.expression, tables=tables, depth=depth - 1)
        shape = source.randrange(8)
        if shape == 0:
            other = f" else {make(kind)}" if self.chance(0.8) else ""
            if self.chance(0.3):
                of = source.choice(KINDS)
                return f"case {make(of)} when {make(of)} then {make(kind)}{other} end"
            return f"case when {make('BOOLEAN')} then {make(kind)}{other} end"
        if shape == 1:
            return f"coalesce({make(kind)}, {make(kind)})"
        if shape == 2 and kind != "BOOLEAN":
            return f"nullif({make(kind)}, {make(kind)})"
        return getattr(self, kind.lower())(make)

    def integer(self, make) -> str:
        source = self.source
        choices = [
            lambda: f"({make('INTEGER')} {source.choice('+-*')} {make('INTEGER')})",
            lambda: f"({make('INTEGER')} % {source.choice(['7', '3', '(-4)'])})",
            lambda: f"abs({make('INTEGER')})",
            lambda: f"(- {make('INTEGER')})",
            lambda: f"cast({make(source.choice(['DECIMAL', 'DOUBLE', 'BIGINT', 'BOOLEAN']))} as integer)",
        ]
        return source.choice(choices)()

    def bigint(self, make) -> str:
        source = self.source
        choices = [
            lambda: f"({make('BIGINT')} {source.choice('+-*')} {make(source.choice(['INTEGER', 'BIGINT']))})",
            lambda: f"mod({make('BIGINT')}, {source.choice(['7', '10', '(-3)'])})",
            lambda: f"length({make('VARCHAR')})",
            lambda: f"({make('DATE')} - {make('DATE')})",
            lambda: (
                f"{source.choice(['year', 'month', 'day'])}({make(source.choice(['DATE', 'TIMESTAMP']))})"
            ),
            lambda: f"extract({source.choice(['year', 'month', 'day'])} from {make('DATE')})",
            lambda: f"cast({make(source.choice(['DECIMAL', 'DOUBLE', 'INTEGER']))} as bigint)",
        ]
        return source.choice(choices)()

    def decimal(self, make) -> str:
        source = self.source
        to = source.choice(["9,2", "18,4", "38,10", "4,1"])
        choices = [
            lambda: (
                f"({make('DECIMAL')} {source.choice('+-*')} {make(source.choice(['DECIMAL', 'INTEGER']))})"
            ),
            lambda: f"({make('DECIMAL')} % {source.choice(['7', '0.3', '2.50'])})",
            lambda: f"{source.choice(['abs', 'floor', 'ceil'])}({make('DECIMAL')})",
            lambda: f"round({make('DECIMAL')}, {source.choice([0, 1, 1, 2, 3])})",
            lambda: f"cast({make(source.choice(NUMBERS))} as decimal({to}))",
        ]
        return source.choice(choices)()

    def double(self, make) -> str:
        source = self.source
        number = source.choice(NUMBERS)
        choices = [
            lambda: f"({make('DOUBLE')} {source.choice('+-*')} {make(number)})",
            lambda: f"({make(number)} / {make(source.choice(NUMBERS))})",
            lambda: f"({make(number)} / nullif({make(source.choice(NUMBERS))}, 0))",
            lambda: f"{source.choice(['abs', 'floor', 'ceil'])}({make('DOUBLE')})",
            lambda: f"round({make('DOUBLE')}, {source.choice([0, 1, 2])})",
            lambda: f"sqrt(abs({make(number)}))",
            lambda: f"cast({make(number)} as double)",
        ]
        return source.choice(choices)()

    def date(self, make) -> str:
        source = self.source
        time = f"interval '{source.randint(1, 14)}' {source.choice(['DAY', 'MONTH', 'YEAR'])}"
        choices = [
            lambda: f"({make('DATE')} {source.choice('+-')} {source.choice(['1', '31', '365', 'x.k'])})",
            lambda: f"cast(({make('DATE')} {source.choice('+-')} {time}) as date)",
            lambda: f"cast({make('TIMESTAMP')} as date)",
        ]
        return source.choice(choices)()

    def timestamp(self, make) -> str:
        source = self.source
        unit = source.choice(["DAY", "MONTH", "YEAR"])
        choices = [
            lambda: f"({make('TIMESTAMP')} {source.choice('+-')} interval '{source.randint(1, 14)}' {unit})",
            lambda: f"cast({make('DATE')} as timestamp)",
        ]
        return source.choice(choices)()

    def varchar(self, make) -> str:
        source = self.source
        # A DOUBLE is written with other digits.
        of = source.choice([kind for kind in KINDS if kind not in ("DOUBLE", "VARCHAR")])
        choices = [
            lambda: f"({make('VARCHAR')} || {make('VARCHAR')})",
            lambda: f"substring({make('VARCHAR')}, {source.randint(1, 4)}, {source.randint(0, 4)})",
            # Other letters than A to Z are not changed. See docs/sql/README.md.
            lambda: f"{source.choice(['upper', 'lower'])}(x.s)",
            lambda: f"trim({make('VARCHAR')})",
            lambda: f"cast({make(of)} as varchar)",
        ]
        return source.choice(choices)()

    def boolean(self, make) -> str:
        source = self.source
        kind = source.choice(KINDS)
        # Numbers of all types can be compared.
        other = source.choice(NUMBERS) if kind in NUMBERS else kind
        pattern = "".join(
            source.choice(["a", "b", "%", "%", "_", "é", "A"]) for _ in range(source.randint(0, 4))
        )
        negated = source.choice(["", "not "])
        choices = [
            lambda: f"({make(kind)} {source.choice(COMPARISONS)} {make(other)})",
            lambda: f"({make(kind)} {source.choice(COMPARISONS)} {make(other)})",
            lambda: f"({make('BOOLEAN')} {source.choice(['and', 'or'])} {make('BOOLEAN')})",
            lambda: f"(not {make('BOOLEAN')})",
            lambda: f"({make(kind)} is {negated}null)",
            lambda: f"({make(kind)} {negated}between {make(other)} and {make(other)})",
            lambda: f"({make(kind)} {negated}in ({make(kind)}, {make(kind)}, {self.constant(kind)}))",
            lambda: f"({make('VARCHAR')} {negated}like '{pattern}')",
        ]
        return source.choice(choices)()

    def aggregate(self, tables: list[str], depth: int) -> str:
        source = self.source
        name = source.choice(["count", "sum", "avg", "min", "max"])
        distinct = "distinct " if self.chance(0.2) else ""
        kind = source.choice(NUMBERS if name in ("sum", "avg") else KINDS)
        value = self.expression(kind, tables, depth)
        if name in ("sum", "avg") and kind == "DOUBLE":
            # Large numbers that cancel each other leave digits that depend on the order.
            value = f"abs({value})"
            self.rounds = True
        return "count(*)" if name == "count" and self.chance(0.3) else f"{name}({distinct}{value})"

    def query(self) -> str:
        source = self.source
        tables = ["x"]
        rows = source.choice(
            ["a as x", "a as x", "b as x", "(select * from a union all select * from b) as x", "join", "join"]
        )
        word = ""
        conditions = []
        if rows == "join":
            tables = ["x", "y"]
            kind = source.choice(KINDS)
            word = source.choice(["join", "left join", "right join", "full join"])
            conditions = ["x.k = y.k"] if self.chance(0.4) else []
            if not conditions or self.chance(0.5):
                conditions.append(f"{self.expression(kind, ['x'], 1)} = {self.expression(kind, ['y'], 1)}")
            if self.chance(0.3):
                conditions.append(self.expression("BOOLEAN", tables, 1))
            rows = f"a as x {word} b as y on {' and '.join(conditions)}"
        depth = source.choice([1, 2, 2, 3])
        where = f" where {self.expression('BOOLEAN', tables, depth)}" if self.chance(0.5) else ""
        if where and self.chance(0.2):
            kind = source.choice(KINDS)
            inside = source.choice(["in", "not in"])
            values = self.expression(kind, ["z"], 1).replace("x.", "z.")
            where += f" {source.choice(['and', 'or'])} {self.expression(kind, tables, 1)} {inside}"
            where += f" (select {values} from b as z)"
        self.parts = {
            "rows": rows,
            "word": word,
            "conditions": conditions,
            "where": where.removeprefix(" where "),
        }
        listed = [self.expression(source.choice(KINDS), tables, depth) for _ in range(source.randint(1, 4))]
        shape = source.choice(["rows", "rows", "distinct", "group", "group", "all"])
        tail = ""
        if shape in ("group", "all"):
            keys = listed[: source.randint(1, 2)] if shape == "group" else []
            listed = keys + [self.aggregate(tables, depth - 1) for _ in range(source.randint(1, 3))]
            if keys:
                tail = f" group by {', '.join(str(number + 1) for number in range(len(keys)))}"
                if self.chance(0.3):
                    tail += f" having {self.aggregate(tables, 1)} is not null and count(*) > 1"
        columns = ", ".join(f"{text} as c{number}" for number, text in enumerate(listed))
        query = f"select {'distinct ' if shape == 'distinct' else ''}{columns} from {rows}{where}{tail}"
        if self.chance(0.4) and not self.rounds:
            nulls = ["", " nulls first", " nulls last"]
            order = [
                f"{number + 1}{source.choice(['', ' desc'])}{source.choice(nulls)}"
                for number in range(len(listed))
            ]
            source.shuffle(order)
            query += f" order by {', '.join(order)}"
            if self.chance(0.5):
                query += f" limit {source.choice([0, 1, 10, 1000])} offset {source.choice([0, 0, 3])}"
        return query


def attempt(text: str, file: Path | None = None, **options) -> dict | str:
    try:
        return run(text, file=file, **options)[-1]
    except RuntimeError as error:
        return str(error)


def equal(left: dict | str, right: dict | str, ordered: bool) -> bool:
    """Two results of the engine. Only the last digits of a DOUBLE may differ, or the order of the rows."""
    if isinstance(left, str) or isinstance(right, str):
        return left == right
    if left["columns"] != right["columns"] or len(left["rows"]) != len(right["rows"]):
        return False
    types = [column["type"] for column in left["columns"]]
    both = [
        [[as_actual(value, of) for value, of in zip(row, types, strict=True)] for row in result["rows"]]
        for result in (left, right)
    ]
    if not ordered:
        both = [sorted(rows, key=sort_key) for rows in both]
    return all(all(map(same, *rows)) for rows in zip(*both, strict=True))


def differs_from_itself(
    source: random.Random, text: str, cut: dict, one, query: str, folder: Path
) -> tuple[str | None, bool, list[str]]:
    """What goes wrong if the query runs in another way, or nothing, whether only the query as it is
    written has an error, and the errors that need a reason."""
    many = attempt(text, threads=8, **cut)
    if not equal(one, many, True):
        return f"8 threads {cut}\n{one}\n{many}", False, []
    errors = [one] if isinstance(one, str) else []
    memory = source.choice(["8KB", "64KB", "400KB"])
    little = attempt(text, threads=source.choice([1, 8]), memory=memory, **cut)
    if not (isinstance(little, str) and MEMORY.match(little)) and not equal(one, little, True):
        # Another one of several errors can come first.
        if not (errors and isinstance(little, str) and is_about_values(little)):
            return f"{memory} {cut}\n{one}\n{little}", False, []
        errors.append(little)
    without = source.choice([RULES, [source.choice(RULES)]])
    file = folder / "t.qry" if source.random() < 0.5 else None
    written = attempt(text, file, without=without, threads=2)
    if equal(one, written, is_ordered(query)):
        return None, False, errors
    # The query as it is written may have an error that a rule takes away, but not the other way round. It
    # comes from the values, so it is the same without the file and with one thread.
    if isinstance(written, str) and is_about_values(written):
        if attempt(text, without=without, threads=1) == written:
            return None, not errors, [*errors, written]
    return f"without {without}, file {file is not None}\n{one}\n{written}", False, []


def check(seed: int, number: int) -> tuple[str, str]:
    """What came out, and the statements with the difference if there is one."""
    source = random.Random(f"{seed} {number} all types")
    with tempfile.TemporaryDirectory(prefix="quarry-") as name:
        generator = Generator(source, Path(name))
        tables = generator.table("a") + generator.table("b")
        query = generator.query()
        text = f"{tables}{query};\n"
        where = f"{seed} {number}\n{query}"
        cut = {"vector_size": source.choice([3, 100, 2048]), "morsel_rows": source.choice([1, 7, 300])}
        ours = attempt(text, threads=1, **cut)
        problem, only_written, errors = differs_from_itself(source, text, cut, ours, query, Path(name))
        if problem:
            return "the engine disagrees with itself", f"{where}\n{problem}"
        with duckdb.connect(config={"threads": 1}) as connection:
            # An empty text in quotes is null there without this. See docs/sql/README.md.
            connection.execute(tables.replace("(header,", "(header, allow_quoted_nulls false,"))
            kind, text = compare_with(connection, ours, query, where, generator.parts)
            if kind in GOOD:
                reasons = Reasons(connection, query, generator.parts)
                if wrong := next((error for error in errors if not reasons.has_error(error)), None):
                    return "an error that DuckDB does not confirm", f"{where}\n{kind}\n{wrong}"
    return ("same, and an error without the rules" if kind == "same" and only_written else kind), text


def compare_with(connection, ours: dict | str, query: str, where: str, parts: dict) -> tuple[str, str]:
    """Everything but "same" is checked for this query. See reasons.py."""
    if isinstance(ours, str) and not is_about_values(ours):
        return "an error that is not about values", f"{where}\n{ours}"
    try:
        connection.execute(query).fetchall()
    except (duckdb.OutOfRangeException, duckdb.ConversionException) as error:
        if isinstance(ours, str):
            return "error in both", f"{where}\n{ours}\n{error}"
        # It computes a condition for rows that a join leaves out, and the engine does not. If the join comes
        # first, the error is gone.
        kind = "error only in DuckDB"
        if is_wrong(str(error)) and is_right(connection, ours, with_large_products(connection, query)):
            kind = "error only in DuckDB, for a product that fits"
        elif parts["word"] and is_right_in_stages(connection, ours, query, parts):
            kind = "error only in DuckDB, in rows that a join leaves out"
        return kind, f"{where}\n{error}"
    except duckdb.Error as error:
        return "DuckDB does not take the query", f"{where}\n{error}"
    if isinstance(ours, str):
        reason = Reasons(connection, query, parts).of_error(ours)
        if reason is None:
            # Its optimizer takes away what is not needed, and the error with it.
            try:
                connection.execute(query).fetchall()
            except (duckdb.OutOfRangeException, duckdb.ConversionException):
                reason = "error in both"
        return reason or "error only in the engine", f"{where}\n{ours}"
    try:
        compare(ours, connection, query)
    except AssertionError as error:
        if has_other_nulls_only(ours, connection, query):
            return "another type of the year of a null", f"{where}\n{error}"
        if "DECIMAL(38," in str(error) and has_other_digits_only(ours, connection, query):
            return "another type of a wide decimal", f"{where}\n{error}"
        connection.execute("pragma disable_optimizer")
        try:
            compare(ours, connection, query)
        except AssertionError:
            return "different", f"{where}\n{error}"
        except duckdb.Error:
            # Without it an error comes that a filter had taken away. The join may do that too.
            if not is_right_in_stages(connection, ours, query, parts):
                return "different", f"{where}\n{error}"
        return "DuckDB disagrees with itself", f"{where}\n{error}"
    return "same", ""


def is_right(connection, ours: dict, query: str) -> bool:
    try:
        compare(ours, connection, query)
    except (AssertionError, duckdb.Error):
        return False
    return True


def is_right_in_stages(connection, ours: dict, query: str, parts: dict) -> bool:
    try:
        staged = Reasons(connection, query, parts).staged_query()
    except duckdb.Error:
        return False
    return is_right(connection, ours, staged)


def has_other_nulls_only(ours: dict, connection, query: str) -> bool:
    """Whether nothing differs but the year, month or day of a constant null, a BIGINT that is a DOUBLE in
    DuckDB."""
    names = [column[0] for column in connection.execute(query).description]
    types = [expected_type(str(column[1])) for column in connection.description]
    casts = []
    for number, (column, name) in enumerate(zip(ours["columns"], types, strict=True)):
        if column["type"] == name:
            casts.append(names[number])
            continue
        made = re.search(rf"(?:select |distinct |, )((?:(?! as c\d).)*) as {names[number]}\b", query)
        has_values = any(row[number] is not None for row in ours["rows"])
        if (column["type"], name) != ("BIGINT", "DOUBLE") or has_values:
            return False
        if made is None or not re.search(r"\b(extract|year|month|day)\(", made[1]):
            return False
        casts.append(f"cast({names[number]} as bigint) as {names[number]}")
    order = " order by " + query.rpartition(" order by ")[2] if is_ordered(query) else ""
    return is_right(
        connection, ours, f"select {', '.join(casts)} from ({query}) as q{order.split(' limit ')[0]}"
    )


def is_in_order(rows: list[list], query: str) -> bool:
    """Whether rows are in the order that the query asks for by numbers. A NULL comes last without a word."""
    order = re.search(r" order by ((?:\d+(?: desc)?(?: nulls (?:first|last))?(?:, )?)+)[^()]*$", query)
    if order is None:
        return not is_ordered(query)
    keys = [item.split() for item in order[1].split(", ")]

    def before(left: list, right: list) -> bool:
        for key in keys:
            a, b = left[int(key[0]) - 1], right[int(key[0]) - 1]
            if (a is None) != (b is None):
                return (a is None) == ("first" in key)
            if a is None or a == b or (a != a and b != b):
                continue
            # NaN is above everything else.
            smaller = b != b or (a == a and a < b)
            return smaller != ("desc" in key)
        return True

    return all(before(*pair) for pair in pairwise(rows))


def has_other_digits_only(ours: dict, connection, query: str) -> bool:
    """Whether nothing differs but the digits after the point of a DECIMAL(38, ...): as many rows, the same
    values if both have as many digits as the shorter one, and the order that the query asks for."""
    cursor = connection.execute(query)
    theirs = [expected_type(str(column[1])) for column in cursor.description]
    types = [column["type"] for column in ours["columns"]]
    scales = []
    for left, right in zip(types, theirs, strict=True):
        wide = left.startswith("DECIMAL(38,") and right.startswith("DECIMAL(38,")
        if left != right and not wide:
            return False
        scales.append(min(int(name[11:-1]) for name in (left, right)) if left != right else None)

    def rounded(row: list) -> list:
        return [
            value
            if scale is None or value is None
            else value.quantize(Decimal(1).scaleb(-scale), ROUND_HALF_UP)
            for value, scale in zip(row, scales, strict=True)
        ]

    mine = [[as_actual(*pair) for pair in zip(row, types, strict=True)] for row in ours["rows"]]
    others = [[as_expected(*pair) for pair in zip(row, theirs, strict=True)] for row in cursor.fetchall()]
    if len(mine) != len(others) or not is_in_order(mine, query):
        return False
    with localcontext(prec=80):
        # Rows that are equal without the last digits can come in another order.
        left, right = (sorted(map(rounded, rows), key=sort_key) for rows in (mine, others))
    return all(all(map(same, *rows)) for rows in zip(left, right, strict=True))


# What differs on purpose. See docs/sql/README.md.
GOOD = {
    "same",
    "same, and an error without the rules",
    "error in both",
    "error only in DuckDB, in rows that a join leaves out",
    "error only in DuckDB, for a product that fits",
    "error only in the engine, beside a null",
    "another type of a wide decimal",
    "another type of the year of a null",
    "DuckDB disagrees with itself",
    "division by zero",
    "year out of range",
}


def check_many(seed: int, numbers, workers: int = 8) -> list[tuple[str, str]]:
    with ThreadPoolExecutor(workers) as pool:
        return list(pool.map(lambda number: check(seed, number), numbers))


def main() -> int:
    seed, seconds = int(sys.argv[1]), float(sys.argv[2])
    end = time.monotonic() + seconds
    counts: Counter[str] = Counter()
    step = 200
    for begin in count(0, step):
        if time.monotonic() > end:
            break
        for kind, text in check_many(seed, range(begin, begin + step), 6):
            counts[kind] += 1
            if kind not in GOOD or (kind != "same" and "-v" in sys.argv):
                print(f"-- {kind}\n{text[:3000]}\n", flush=True)
    print(dict(counts))
    return 0 if set(counts) <= GOOD else 1


if __name__ == "__main__":
    sys.exit(main())
