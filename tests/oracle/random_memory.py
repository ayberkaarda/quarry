"""Random queries with little memory and many threads.

`uv run random_memory.py SEED SECONDS` runs until the time is over and prints what is wrong. For
every query it looks for the smallest limit with which one thread finishes. Near it, and with more,
any number of threads has to give the same rows in the same order. That there is not enough memory is
an error too, but only from the limit on that is always enough. docs/internals/execution.md says which
one that is, and so does the message. The tests run a fixed number of queries with a fixed seed.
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

from engine import compare, run

COLUMNS = {
    "id": "integer",
    "k": "integer",
    "g": "bigint",
    "d": "decimal(9,2)",
    "s": "varchar",
    "l": "varchar",
}
THREADS = [2, 3, 8, 16, 64]


class Generator:
    def __init__(self, source: random.Random, folder: Path):
        self.source = source
        self.folder = folder

    def chance(self, probability: float) -> bool:
        return self.source.random() < probability

    def table(self, name: str) -> str:
        """Between no and 6,000 rows. Few rows have texts of up to 300 KB."""
        source = self.source
        size = source.choice([0, 40, 40, 700, 2500, 6000])
        longest = {0: 1, 40: source.choice([100, 20_000, 300_000])}.get(size, source.choice([10, 100, 1_500]))
        most = source.choice([1, 30, 1000, 10 * size + 1])  # different keys
        nulls = source.choice([0, 0.05, 0.4])

        def value(text) -> str:
            return "" if self.chance(nulls) else str(text)

        path = self.folder / f"{name}.csv"
        with path.open("w", encoding="utf-8", newline="") as file:
            file.write(",".join(COLUMNS) + "\n")
            for number in range(size):
                length = source.randint(1, longest) if self.chance(0.7) else longest
                fields = [
                    number,
                    value(source.randrange(most)),
                    value(source.randrange(7)),
                    value(source.randint(-9999, 9999) / 4),
                    value(f"text {source.randrange(most)}"),
                    value(f"{source.randrange(most)}{'xyz'[number % 3] * length}"),
                ]
                file.write(",".join(map(str, fields)) + "\n")
        columns = ", ".join(f"{column} {kind}" for column, kind in COLUMNS.items())
        copy = f"copy {name} from '{path.as_posix()}' (header, delimiter ',')"
        return f"create table {name} ({columns});\n{copy};\n"

    def columns(self, alias: str, number: int) -> list[str]:
        return [f"{alias}.{column}" for column in self.source.sample(list(COLUMNS), number)]

    def rows(self) -> tuple[str, list[str]]:
        """What comes after FROM, and some of its columns."""
        source = self.source
        kind = source.choice(["table", "union", "join", "join", "left join", "full join", "three"])
        if kind == "table":
            return "a", self.columns("a", 3)
        if kind == "union":
            parts = " union all ".join(f"select * from {source.choice('abc')}" for _ in range(3))
            return f"({parts}) as u", self.columns("u", 3)
        key = source.choice(["id", "id", "s", "l", "k"])
        text = f"a {'join' if kind == 'three' else kind} b on a.id = b.id"
        if kind != "three":
            text = f"a {kind} b on a.{key} = b.{key}"
            if self.chance(0.3):
                text += " and a.d < b.d"
            return text, self.columns("a", 2) + self.columns("b", 2)
        other = source.choice(["id", "s", "l"])
        return f"{text} left join c on b.{other} = c.{other}", self.columns("a", 2) + self.columns("c", 2)

    def query(self) -> str:
        source = self.source
        text, columns = self.rows()
        kind = source.choice(["rows", "order", "order", "group", "group", "distinct", "count", "nested"])
        first, second = columns[:2]
        where = ""
        if self.chance(0.2):
            word = source.choice(["exists", "not exists"])
            where = f" where {word} (select 1 from c as z where z.s = {columns[0].split('.')[0]}.s)"
        listed = ", ".join(f"{column} as c{number}" for number, column in enumerate(columns))
        if kind in ("rows", "order", "distinct"):
            query = f"select {'distinct ' if kind == 'distinct' else ''}{listed} from {text}{where}"
        elif kind == "group":
            query = (
                f"select {first} as c0, {second} as c1, count(*) as n, min({columns[-1]}) as m, "
                f"max({columns[-2]}) as o from {text}{where} group by {first}, {second}"
            )
        elif kind == "count":
            query = f"select count(distinct {first}) as n, count(distinct {second}) as m from {text}{where}"
        else:
            query = (
                f"select max(n) as n, max(m) as m from (select {first} as f, count(*) as n, "
                f"max({second}) as m from {text}{where} group by {first}) as x"
            )
        if kind == "order" or (kind in ("group", "distinct") and self.chance(0.4)):
            query += f" order by {source.choice(['1', '2 desc', '2, 1 desc'])}"
        return query


def attempt(text: str, **options) -> list[dict] | str:
    try:
        return run(text, **options)[-1]
    except RuntimeError as error:
        return str(error)


def wants_memory(result) -> bool:
    return isinstance(result, str) and result.startswith("out of memory")


def enough(result: str) -> int:
    """The limit that the message says is enough."""
    found = re.search(r"for rows like these (\d+) (\w+) are enough", result)
    return int(found[1]) * {"bytes": 1, "KB": 1024, "MB": 1024**2}[found[2]]


def contradiction(result) -> bool:
    """Whether the message names less memory than there was."""
    found = isinstance(result, str) and re.search(r"needs (\d+) (\w+) at once, and only (\d+) (\w+)", result)
    return bool(found) and found[2] == found[4] and int(found[1]) < int(found[3])


def check(seed: int, number: int) -> tuple[str, str]:
    """What came out, and the statements with the difference if there is one."""
    source = random.Random(f"{seed} {number}")
    with tempfile.TemporaryDirectory(prefix="quarry-") as name:
        generator = Generator(source, Path(name))
        tables = "".join(generator.table(table) for table in "abc")
        query = generator.query()
        text = f"{tables}{query};\n"
        with duckdb.connect(config={"threads": 1}) as connection:
            connection.execute(tables)
            rows = connection.execute(f"select count(*) from ({query}) as q").fetchone()[0]
            if rows > 60_000:
                return "too many rows", query
            expected = attempt(text, threads=1)
            if isinstance(expected, str):
                return "an error", f"{query}\n{expected}"
            try:
                # Rows that are equal for the order can come in another one there.
                compare(expected, connection, query.split(" order by ")[0])
            except AssertionError as error:
                return "different", f"{query}\n{error}"

        unlucky = []

        def problem_with(limit: int) -> str | None:
            """With many threads. Below what is always enough it can be luck who finishes."""
            options = {
                "threads": source.choice(THREADS),
                "worker_memory": source.choice([1, 1, None]),
                "morsel_rows": source.choice([10, 100, None]),
                "vector_size": source.choice([50, 2048, 2048]),
            }
            for _ in range(4):
                result = attempt(text, memory=str(limit), **options)
                if result == expected:
                    return None
                if not wants_memory(result) or contradiction(result) or enough(result) <= limit:
                    break
                unlucky.append((limit, options, result))
                limit = enough(result)
            return f"{options}\n{limit}\n{result if isinstance(result, str) else 'other rows'}"

        # The smallest limit for one thread.
        limit = 2_000
        while True:
            result = attempt(text, threads=1, memory=str(limit))
            if not wants_memory(result):
                break
            if contradiction(result) or limit > enough(result):
                return "one thread fails", f"{query}\n{limit}\n{result}"
            limit = limit * 5 // 4
        if result != expected:
            return "one thread gives other rows", f"{query}\n{limit}"
        for factor in (0.8, 1, 1, 1.1, 1.5, 3, 10, 40):
            if problem := problem_with(int(limit * factor)):
                return "threads or memory change the result", f"{query}\nenough for one: {limit}\n{problem}"
        unlucky = [each for each in unlucky if each[0] >= limit]
    if unlucky:
        return "one thread needs less", f"{query}\nenough for one: {limit}\n{unlucky}"
    return "same", ""


GOOD = {"same", "one thread needs less", "too many rows"}


def check_many(seed: int, numbers) -> list[tuple[str, str]]:
    with ThreadPoolExecutor(6) as pool:
        return list(pool.map(lambda number: check(seed, number), numbers))


def main() -> int:
    seed, seconds = int(sys.argv[1]), float(sys.argv[2])
    end = time.monotonic() + seconds
    counts: Counter[str] = Counter()
    step = 24
    for begin in count(0, step):
        if time.monotonic() > end:
            break
        for number, (kind, text) in enumerate(check_many(seed, range(begin, begin + step)), begin):
            counts[kind] += 1
            if kind not in GOOD or (kind != "same" and "-v" in sys.argv):
                print(f"-- {kind}: {seed} {number}\n{text}\n", flush=True)
    print(dict(counts))
    return 0 if set(counts) <= GOOD else 1


if __name__ == "__main__":
    sys.exit(main())
