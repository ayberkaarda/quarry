"""The reader that was written from the description of the format gives the same rows as the engine."""

import math
from pathlib import Path

import pytest

import qry_reader
from engine import as_actual, run

TESTS = Path(__file__).resolve().parents[1]
FILES = [TESTS / "unit" / "example.qry", *sorted((TESTS / "fuzz" / "corpus" / "table").glob("*.qry"))]


def test_checksum():
    assert qry_reader.crc32c(b"123456789") == 0xE3069283


def same(left, right) -> bool:
    both = isinstance(left, float) and isinstance(right, float)
    if both and (math.isnan(left) or math.isnan(right)):
        return math.isnan(left) and math.isnan(right)
    return type(left) is type(right) and left == right


@pytest.mark.parametrize("path", FILES, ids=lambda path: path.name)
def test_same_rows(path):
    encodings = set()
    for table in qry_reader.read(path):
        result = run(f"select * from {table.name};", file=path)[0]
        types = [column["type"] for column in result["columns"]]
        assert [column.name for column in table.columns] == [column["name"] for column in result["columns"]]
        rows = [
            [as_actual(value, kind) for value, kind in zip(row, types, strict=True)] for row in result["rows"]
        ]
        assert len(rows) == table.rows
        for number, row in enumerate(rows):
            for value, column in zip(row, table.data, strict=True):
                assert same(column[number], value), (
                    f"{table.name}, row {number}: {column[number]!r}, {value!r}"
                )
        encodings |= {segment.encoding for segment in table.segments}
    if path.name == "example.qry":
        assert encodings == {0, 1, 2, 3, 4}
