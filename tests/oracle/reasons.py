"""Whether a difference from DuckDB has the reason that docs/sql/README.md gives, for one query at hand.

An error of the engine names the expression that failed. So DuckDB can be asked about that expression alone:
over the rows that the query gives to it, or over the table if it is a part of a join. A difference that has
none of the reasons is a finding, and somebody has to look at it.
"""

import re
from decimal import ROUND_HALF_UP, Decimal, localcontext

import duckdb

# What the values of an expression can cause. Everything else is a mistake of the engine: an internal error, a
# damaged file, or a crash without a word.
VALUES = re.compile(
    r"overflow: .+ (does not fit in [A-Z]+(\(\d+,\d+\))?|is not between the years 1 and 9999)\n"
    r"|error: division by zero: "
)
MEMORY = re.compile(r"out of memory: .+ needs ")
PARTNERS = ("has_x and has_y", "not has_x", "not has_y")
OPERATORS = r"<=|>=|<>|\|\||[-+*/%=<>]|not between|between|and|not in|in|like"


def is_about_values(error: str) -> bool:
    return VALUES.match(error) is not None


def is_wrong(error: str) -> bool:
    """DuckDB says that some products do not fit that do, as -2147483648 * 4294967296 in a BIGINT."""
    found = re.search(r"Overflow in multiplication of INT(\d+) \((-?\d+) \* (-?\d+)\)", error)
    if not found:
        return False
    bits, left, right = map(int, found.groups())
    return -(2 ** (bits - 1)) <= left * right < 2 ** (bits - 1)


def says_nonsense(error: str) -> bool:
    """Whether an error says that a number does not fit that does, as "7 + 1 does not fit in INTEGER"."""
    number = r"(-?[\d.]+(?:e[+-]?\d+)?)"
    found = re.match(
        rf"overflow: (?:{number} ([-+*]) {number}|(-|abs)\({number}\)|{number})"
        r" does not fit in (INTEGER|BIGINT|DECIMAL\((\d+),(\d+)\))\n",
        error,
    )
    if not found:
        return False
    left, sign, right, call, inside, alone, kind, width, scale = found.groups()
    with localcontext(prec=100):
        if sign:
            left, right = Decimal(left), Decimal(right)
            value = {"+": left + right, "-": left - right, "*": left * right}[sign]
        else:
            value = -Decimal(inside) if call == "-" else abs(Decimal(inside or alone))
            value = Decimal(alone) if alone else value
        if width:
            return abs(value.quantize(Decimal(1).scaleb(-int(scale)), ROUND_HALF_UP)) < 10 ** (
                int(width) - int(scale)
            )
        most = 2 ** (31 if kind == "INTEGER" else 63)
        return -most <= value.to_integral_value() < most


def split(text: str, pattern: str) -> list[str]:
    """The parts between the words of a pattern that are outside of all parentheses and texts."""
    parts, depth, begin, place = [], 0, 0, 0
    while place < len(text):
        if text[place] == "'":
            place = text.index("'", place + 1) + 1
            continue
        depth += {"(": 1, ")": -1}.get(text[place], 0)
        found = re.compile(rf" ({pattern}) ").match(text, place) if depth == 0 else None
        if found:
            parts.append(text[begin:place])
            begin = place = found.end()
            continue
        place += 1
    return [*parts, text[begin:]]


def place_of(error: str, query: str) -> tuple[int, int] | None:
    """Where the expression is that failed. The message shows a part of the line, and marks below it."""
    lines = error.split("\n")
    for number, line in enumerate(lines[:-1]):
        marks = lines[number + 1]
        if line.startswith("line ") and marks.strip() and not marks.strip(" ^"):
            head = line.index(": ") + 2
            begin = query.find(line[head:].rstrip(";"))
            first = begin + marks.index("^") - head
            end = first + marks.count("^")
            if begin < 0 or first < begin:
                return None
            return first, end if len(marks.rstrip()) < len(line) else end_of(query, first)
    return None


def end_of(query: str, begin: int) -> int:
    """Where an expression ends that is longer than the part of the line in the message."""
    around = groups(query, begin, begin)
    if around and around[0][0] == begin:
        return around[0][1]
    first = query.index("(", begin)
    return next(end for start, end in groups(query, first + 1, first + 1) if start == first + 1) + 1


def groups(query: str, begin: int, end: int) -> list[tuple[int, int]]:
    """What is between the parentheses around a place, from the inside out."""
    result, open_ones, place = [], [], 0
    while place < len(query):
        if query[place] == "'":
            place = query.index("'", place + 1)
        elif query[place] == "(":
            open_ones.append(place + 1)
        elif query[place] == ")":
            first = open_ones.pop()
            if first <= begin and end <= place:
                result.append((first, place))
        place += 1
    return result


class Reasons:
    """Asks DuckDB about the parts of one query. `parts` is `Generator.parts`."""

    def __init__(self, connection, query: str, parts: dict):
        self.connection = connection
        self.query = query
        self.parts = parts
        connection.execute("pragma disable_optimizer")
        self.rows = parts["rows"]
        self.staged = False

    def fails(self, sql: str) -> bool:
        """Whether a value in it is too large, and nothing else is wrong."""
        try:
            self.connection.execute(sql).fetchall()
        except (duckdb.OutOfRangeException, duckdb.ConversionException):
            return True
        return False

    def has_error(self, error: str) -> bool:
        """Whether the expression that an error names fails in DuckDB too, for some row of the tables."""
        place = place_of(error, self.query)
        if place is None or not is_about_values(error) or says_nonsense(error):
            return False
        text = self.query[slice(*place)]
        names = set(re.findall(r"\b([xyz])\.", text))
        every = {"x": self.parts["rows"], "z": "b as z"}
        if self.parts["word"]:
            # A row without a partner has nulls instead.
            for name, table in ("x", "a"), ("y", "b"):
                every[name] = f"(from {table} union all by name select null as k) as {name}"
        rows = ", ".join(every[name] for name in sorted(names)) or "(select 1) as one"
        try:
            if "division by zero" in error:
                operands = divided(text)
                return len(operands) == 2 and self.has_rows(rows, "true", f"try({operands[1]}) = 0")
            if "between the years" in error:
                return self.has_rows(rows, "true", f"try(year({text})) not between 1 and 9999")
            return self.fails(f"select {text} from {rows}")
        except duckdb.Error:
            return False

    def one(self, sql: str):
        return self.connection.execute(sql).fetchone()[0]

    def stage(self, with_where: bool = False) -> None:
        """Computes the join first, and each condition only for pairs for which the ones before it are true.
        So nothing is computed for a row that the join leaves out."""
        if self.staged or not self.parts["word"]:
            return
        self.staged = True
        conditions = list(self.parts["conditions"])
        if with_where:
            # The planner moves conditions that can never fail to the front, also those of WHERE.
            if self.parts["word"] == "join" and self.parts["where"]:
                conditions += split(self.parts["where"], "and")
            conditions.sort(key=lambda text: self.fails(f"select {text} from a as x, b as y"))
        # For an inner join each one can be a step of its own. DuckDB computes the left side of IN (SELECT ...)
        # before a CASE around it.
        steps = conditions[1:] if self.parts["word"] == "join" else []
        condition = "true"
        for part in reversed(conditions[:1] if steps else conditions):
            condition = f"case when {part} then {condition} else false end"
        # A null is equal to nothing, so then there are no pairs, and no key has to be computed.
        if any(self.is_never_true(part) for part in self.parts["conditions"]):
            condition = "false"
        partners = "x.rowid is not null as has_x, y.rowid is not null as has_y"
        join = f"a as x {self.parts['word']} b as y on {condition}"
        self.connection.execute(f"create temp table joined as select x, y, {partners} from {join}")
        for part in steps:
            self.connection.execute(
                f"create or replace temp table joined as select * from joined where {part}"
            )
        self.rows = "joined"

    def is_never_true(self, condition: str) -> bool:
        sides = split(condition, "=")
        return len(sides) == 2 and any(self.is_null(self.table_of(side), "true", side) for side in sides)

    def is_null(self, rows: str, condition: str, text: str) -> bool:
        """Whether a value is null in all rows, without an error."""
        if text.startswith("(select "):
            text = text.removeprefix("(select ").removesuffix(" from b as z)")
            rows, condition = "b as z", "true"
        try:
            return not self.has_rows(rows, condition, f"({text}) is not null")
        except (duckdb.OutOfRangeException, duckdb.ConversionException):
            return False

    def staged_query(self) -> str:
        self.stage(with_where=True)
        return self.query.replace(f" from {self.parts['rows']}", f" from {self.rows}", 1)

    def scope(self, begin: int) -> tuple[str, str, str]:
        """The rows that an expression at a place gets, a condition for them, and where its clause begins."""
        rows = self.query.index(f" from {self.parts['rows']}")
        after = rows + len(f" from {self.parts['rows']}")
        inner = self.query.find(" from b as z)", after)
        if inner > begin >= self.query.rfind("(select ", 0, inner) >= after:
            return "b as z", "true", "subquery"
        if begin < rows:
            self.stage()
            return self.rows, self.parts["where"] or "true", "list"
        if begin < after:
            return "", "true", "join"
        self.stage()
        return self.rows, "true", "where" if begin < after + len(self.parts["where"]) + 7 else "list"

    def table_of(self, text: str) -> str:
        """The table of a key of a join. One without a column belongs to the side that it stands on."""
        return "b as y" if re.search(r"\by\.", text) else "a as x"

    def has_rows(self, rows: str, condition: str, test: str) -> bool:
        return (
            self.one(f"select count(*) from (select 1 from {rows} where ({condition}) and ({test})) as q") > 0
        )

    def of_error(self, error: str) -> str | None:
        """Why the engine has an error and DuckDB has none, or nothing if there is no reason."""
        try:
            return self.look_at(error)
        except duckdb.Error:
            return None

    def look_at(self, error: str) -> str | None:
        place = place_of(error, self.query)
        if place is None or not is_about_values(error) or says_nonsense(error):
            return None
        begin, end = place
        text = self.query[begin:end]
        rows, condition, clause = self.scope(begin)
        if clause == "join":
            tables = {name for name in "xy" if re.search(rf"\b{name}\.", text)}
            rows = "a as x, b as y" if len(tables) == 2 else self.table_of(text)
        if condition != "true" and self.fails(f"select {condition} from {rows}"):
            condition = "true"
        if "division by zero" in error:
            operands = divided(text)
            if len(operands) == 2 and self.has_rows(rows, condition, f"try({operands[1]}) = 0"):
                return "division by zero"
            return None
        if "between the years" in error:
            outside = f"try(year({text})) not between 1 and 9999"
            return "year out of range" if self.has_rows(rows, condition, outside) else None
        if clause == "join":
            for part in self.parts["conditions"]:
                sides = split(part, "=")
                if len(sides) == 2 and text in part:
                    own, other = sides if text in sides[0] else reversed(sides)
                    # No row has a partner if one side has no key.
                    if (
                        self.fails(f"select {own} from {self.table_of(own)}")
                        and self.fails(f"select {text} from {self.table_of(own)}")
                        and self.is_null(self.table_of(other), "true", other)
                    ):
                        return "error only in the engine, beside a null"
        for first, last in groups(self.query, begin, end):
            inside = self.query[first:last]
            call = self.query[:first].endswith("nullif(")
            operands = split_arguments(f"({inside})") if call else split(inside, OPERATORS)
            mine = [operand for operand in operands if text in operand]
            others = [operand for operand in operands if text not in operand]
            if len(operands) < 2 or not mine or inside.startswith("select "):
                continue
            if clause == "join":
                rows = "a as x, b as y"
            if self.is_skipped(text, mine[0], others, rows, condition):
                return "error only in the engine, beside a null"
        if clause == "where":
            for part in split(self.parts["where"], "and|or"):
                operands = split(part, OPERATORS)
                mine = [operand for operand in operands if text in operand]
                others = [operand for operand in operands if text not in operand]
                if mine and self.is_skipped(text, mine[0], others, rows, condition):
                    return "error only in the engine, beside a null"
        subject = subject_of(self.query, begin)
        if subject:
            own = self.query[subject[1] : end_of_when(self.query, subject[1])]
            if self.is_skipped(text, own, [subject[0]], rows, condition):
                return "error only in the engine, beside a null"
        return None

    def is_skipped(self, text: str, own: str, others: list[str], rows: str, condition: str) -> bool:
        """Whether DuckDB finds the error too if it has to compute this side, and the other one is null. The
        side can have another error than the one in `text`, so that has to fail alone too."""
        parts = [condition]
        if rows == "joined":
            # Rows without a partner come after the others and are computed for themselves.
            parts = [f"({condition}) and {pair}" for pair in PARTNERS]
        bad = [
            part
            for part in parts
            if all(self.fails(f"select {side} from {rows} where {part}") for side in (own, text))
        ]
        return bool(bad) and all(any(self.is_null(rows, part, other) for other in others) for part in bad)


def divided(text: str) -> list[str]:
    """Both sides of a division."""
    operands = split(text, "[/%]")
    return split_arguments(text) if len(operands) == 1 and text.startswith("mod(") else operands


def with_large_products(connection, query: str) -> str:
    """The query with each product of BIGINTs computed with more bits, and then cast. DuckDB says of some that
    they do not fit, and they do."""
    place = 0
    while (place := query.find("(", place)) >= 0:
        place += 1
        group = next(((begin, end) for begin, end in groups(query, place, place) if begin == place), None)
        if group is None:
            continue
        inside = query[slice(*group)]
        operands = split(inside, r"\*")
        if len(operands) != 2:
            continue
        try:
            rows = "a as x, b as y, b as z"
            kind = connection.execute(f"describe select ({inside}) from {rows}").fetchone()[1]
        except duckdb.Error:
            continue
        if kind == "BIGINT":
            larger = f"(cast(cast({operands[0]} as hugeint) * {operands[1]} as bigint))"
            query = query.replace(f"({inside})", larger)
            place += len("cast(cast(")
    return query


def words(text: str, begin: int):
    """The words outside of parentheses and texts from a place to the end of its parentheses."""
    depth = 0
    for found in re.finditer(r"'[^']*'|[()]|\b(case|when|then|else|end)\b", text[begin:]):
        depth += {"(": 1, ")": -1}.get(found[0], 0)
        if depth < 0:
            return
        if depth == 0 and found[1]:
            yield found[1], begin + found.start(), begin + found.end()


def subject_of(query: str, place: int) -> tuple[str, int] | None:
    """For a place in E of `case S when E then` S and where E begins."""
    for found in reversed(list(re.finditer(r"\bcase ", query[:place]))):
        inner, subject, when = 0, None, 0
        for word, begin, end in words(query, found.end()):
            inner += {"case": 1, "end": -1}.get(word, 0)
            if inner == 0 and word == "when" and begin < place:
                if subject is None:
                    subject = query[found.end() : begin].strip()
                when = end + 1
            elif inner == 0 and word == "then" and begin > place and subject and when:
                return subject, when
            elif inner == 0 and word == "then":
                when = 0
            if inner < 0:
                break
    return None


def end_of_when(query: str, begin: int) -> int:
    inner = 0
    for word, place, _ in words(query, begin):
        inner += {"case": 1, "end": -1}.get(word, 0)
        if inner == 0 and word == "then":
            return place - 1
    return len(query)


def split_arguments(call: str) -> list[str]:
    """`mod(a, b)` as a and b."""
    inside = call[call.index("(") + 1 : -1]
    parts, depth, begin = [], 0, 0
    for place, letter in enumerate(re.sub(r"'[^']*'", lambda text: "_" * len(text[0]), inside)):
        depth += {"(": 1, ")": -1}.get(letter, 0)
        if letter == "," and depth == 0:
            parts.append(inside[begin:place])
            begin = place + 1
    return [*parts, inside[begin:]]
