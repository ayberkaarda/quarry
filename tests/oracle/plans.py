"""The plans of the 22 queries over tables of scale 0.01, which are in plans/.

`just plans` writes them again. A test fails if one of them is different, so a change of
a plan has to be part of a commit.
"""

import tempfile
from pathlib import Path

from data import TPCH, generate
from engine import QUERIES, TPCH_QUERIES, run

PLANS = Path(__file__).with_name("plans")


def setup(scale: str = "0.01") -> str:
    folder = generate(scale)
    return "".join(
        f"create table {table} ({columns});\n"
        f"copy {table} from '{(folder / f'{table}.csv').as_posix()}' (header, delimiter ',');\n"
        for table, columns in TPCH.items()
    )


def plan(query: str, file: Path) -> str:
    """The steps. The estimates are not part of it, because their last digit depends on the system."""
    text = (QUERIES / f"{query}.sql").read_text(encoding="utf-8")
    rows = run(f"explain {text}", file=file)[-1]["rows"]
    return "\n".join(row[0].rstrip() for row in rows) + "\n"


def main() -> None:
    PLANS.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory() as folder:
        file = Path(folder) / "tpch.qry"
        run(setup(), file=file)
        for query in TPCH_QUERIES:
            (PLANS / f"{query}.txt").write_text(plan(query, file), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
