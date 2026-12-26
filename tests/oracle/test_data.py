import csv

import pytest

from data import TABLES, generate

ROWS = {
    "region": 5,
    "nation": 25,
    "supplier": 100,
    "customer": 1_500,
    "part": 2_000,
    "partsupp": 8_000,
    "orders": 15_000,
    "lineitem": 60_175,
}


@pytest.mark.parametrize("table", TABLES)
def test_the_generator_writes_the_known_number_of_rows(table):
    with (generate("0.01") / f"{table}.csv").open(encoding="utf-8", newline="") as file:
        assert sum(1 for _ in csv.reader(file)) - 1 == ROWS[table]
