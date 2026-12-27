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
from functools import partial
from itertools import count
from pathlib import Path

import duckdb

from engine import RULES, as_actual, compare, is_ordered, run, same, sort_key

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
        if rows == "join":
            tables = ["x", "y"]
            kind = source.choice(KINDS)
            word = source.choice(["join", "left join", "right join", "full join"])
            condition = "x.k = y.k" if self.chance(0.4) else ""
            if not condition or self.chance(0.5):
                equal = f"{self.expression(kind, ['x'], 1)} = {self.expression(kind, ['y'], 1)}"
                condition = f"{condition} and {equal}" if condition else equal
            if self.chance(0.3):
                condition += f" and {self.expression('BOOLEAN', tables, 1)}"
            rows = f"a as x {word} b as y on {condition}"
        depth = source.choice([1, 2, 2, 3])
        where = f" where {self.expression('BOOLEAN', tables, depth)}" if self.chance(0.5) else ""
        if where and self.chance(0.2):
            kind = source.choice(KINDS)
            word = source.choice(["in", "not in"])
            values = self.expression(kind, ["z"], 1).replace("x.", "z.")
            where += f" {source.choice(['and', 'or'])} {self.expression(kind, tables, 1)} {word}"
            where += f" (select {values} from b as z)"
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
) -> str | None:
    """What goes wrong if the query runs in another way, or nothing."""
    many = attempt(text, threads=8, **cut)
    if not equal(one, many, True):
        return f"8 threads {cut}\n{one}\n{many}"
    memory = source.choice(["8KB", "64KB", "400KB"])
    little = attempt(text, threads=source.choice([1, 8]), memory=memory, **cut)
    enough = not (isinstance(little, str) and little.startswith("out of memory"))
    # Another one of several errors can come first.
    if enough and not equal(one, little, True) and not (isinstance(one, str) and isinstance(little, str)):
        return f"{memory} {cut}\n{one}\n{little}"
    without = source.choice([RULES, [source.choice(RULES)]])
    file = folder / "t.qry" if source.random() < 0.5 else None
    written = attempt(text, file, without=without, threads=2)
    # The query as it is written may have an error that a rule takes away, but not the other way round.
    if not equal(one, written, is_ordered(query)) and not isinstance(written, str):
        return f"without {without}, file {file is not None}\n{one}\n{written}"
    return None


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
        if problem := differs_from_itself(source, text, cut, ours, query, Path(name)):
            return "the engine disagrees with itself", f"{where}\n{problem}"
        with duckdb.connect(config={"threads": 1}) as connection:
            # An empty text in quotes is null there without this. See docs/sql/README.md.
            connection.execute(tables.replace("(header,", "(header, allow_quoted_nulls false,"))
            return compare_with(connection, ours, query, where)


# Errors that DuckDB does not have. See docs/sql/README.md.
ON_PURPOSE = {
    "division by zero": "division by zero",
    "year out of range": "is not between the years 1 and 9999",
}


def compare_with(connection, ours: dict | str, query: str, where: str) -> tuple[str, str]:
    try:
        connection.execute(query).fetchall()
    except duckdb.Error as error:
        if isinstance(ours, str):
            return "error in both", f"{where}\n{ours}\n{error}"
        # It computes a condition for rows that a join leaves out, and the engine does not.
        kind = "error only in DuckDB, in a join" if " on " in query else "error only in DuckDB"
        return kind, f"{where}\n{error}"
    if isinstance(ours, str):
        kind = next((kind for kind, text in ON_PURPOSE.items() if text in ours), "error only in the engine")
        if kind not in ON_PURPOSE:
            # Its optimizer takes away what is not needed, and the error with it.
            connection.execute("pragma disable_optimizer")
            try:
                connection.execute(query).fetchall()
            except duckdb.Error:
                kind = "error in both"
            else:
                # It leaves out one side of an operator if the other one is null in all rows that it
                # looks at together, and the keys of a join if the other side has none but nulls.
                nulls = r"cast\(null|nullif\((\S+|\(.*\)), \1\)| join "
                if re.search(nulls, query):
                    kind = "error only in the engine, beside a null"
        return kind, f"{where}\n{ours}"
    try:
        compare(ours, connection, query)
    except AssertionError as error:
        connection.execute("pragma disable_optimizer")
        try:
            compare(ours, connection, query)
        except AssertionError:
            kind = "different"
            if str(error).startswith("types") and "DECIMAL(38," in str(error):
                kind = "another type of a wide decimal"
            return kind, f"{where}\n{error}"
        except duckdb.Error:
            pass  # Without it an error comes that a filter had taken away.
        return "DuckDB disagrees with itself", f"{where}\n{error}"
    return "same", ""


GOOD = {
    "same",
    "error in both",
    "error only in DuckDB, in a join",
    "error only in the engine, beside a null",
    "another type of a wide decimal",
    "DuckDB disagrees with itself",
    *ON_PURPOSE,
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
