"""A second reader for .qry files. It follows docs/internals/file-format.md and is slow on purpose.

If it gives the same rows as the engine, the page is complete.
"""

import struct
from datetime import date, datetime, timedelta
from decimal import Context, Decimal
from pathlib import Path

GROUP = 122_880
NULL, BOOLEAN, INTEGER, BIGINT, DECIMAL, DOUBLE, DATE, TIMESTAMP, VARCHAR = range(9)
FIXED = {BOOLEAN: "<B", INTEGER: "<i", BIGINT: "<q", DOUBLE: "<d", DATE: "<i", TIMESTAMP: "<q"}


def crc32c(data: bytes) -> int:
    value = 0xFFFFFFFF
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ (0x82F63B78 if value & 1 else 0)
    return value ^ 0xFFFFFFFF


class Bytes:
    def __init__(self, data: bytes):
        self.data = data
        self.at = 0

    def take(self, count: int) -> bytes:
        part = self.data[self.at : self.at + count]
        assert len(part) == count, "the end came too early"
        self.at += count
        return part

    def number(self, layout: str):
        return struct.unpack(layout, self.take(struct.calcsize(layout)))[0]

    def u8(self) -> int:
        return self.number("<B")

    def u32(self) -> int:
        return self.number("<I")

    def u64(self) -> int:
        return self.number("<Q")

    def text(self) -> bytes:
        return self.take(self.u32())

    def packed(self, count: int, bits: int) -> list[int]:
        whole = int.from_bytes(self.take((count * bits + 7) // 8), "little")
        assert whole >> (count * bits) == 0
        return [(whole >> (index * bits)) & ((1 << bits) - 1) for index in range(count)]

    def end(self) -> None:
        assert self.at == len(self.data), "there is something left"


class Column:
    def __init__(self, source: Bytes):
        self.name = source.text().decode()
        self.type, self.width, self.scale = source.u8(), source.u8(), source.u8()
        self.distinct = source.u64()
        self.sampled = source.u32()
        self.histogram = [self.value(source) for _ in range(source.u8())]
        self.common = [self.value(source) for _ in range(source.u8())]
        self.counts = [source.u32() for _ in self.common]

    def value(self, source: Bytes):
        """A value as it is stored: texts are bytes, a DECIMAL has no point yet."""
        if self.type == VARCHAR:
            return source.text()
        if self.type == DECIMAL and self.width > 18:
            return int.from_bytes(source.take(16), "little", signed=True)
        return source.number("<q" if self.type == DECIMAL else FIXED[self.type])

    def values(self, source: Bytes, count: int) -> list:
        if self.type != VARCHAR:
            return [self.value(source) for _ in range(count)]
        shortest, bits = source.u32(), source.u8()
        return [source.take(shortest + more) for more in source.packed(count, bits)]

    def shown(self, value):
        """As `engine.as_actual` gives it."""
        if value is None:
            return None
        match self.type:
            case 1:
                return bool(value)
            case 4:
                return Decimal(value).scaleb(-self.scale, Context(prec=60))
            case 6:
                return str(date(1970, 1, 1) + timedelta(days=value))
            case 7:
                return str(datetime(1970, 1, 1) + timedelta(microseconds=value))
            case 8:
                return value.decode()
        return value


class Segment:
    def __init__(self, source: Bytes, column: Column, rows: int):
        self.column, self.rows = column, rows
        self.size, self.checksum, self.nulls, self.encoding = (
            source.u32(),
            source.u32(),
            source.u32(),
            source.u8(),
        )
        self.expected = [source.u32() for _ in range(5)]
        self.rejected = source.u8()
        if self.nulls < rows:
            self.smallest, self.largest = column.value(source), column.value(source)

    def read(self, data: bytes) -> list:
        assert crc32c(data) == self.checksum
        if self.nulls == self.rows:
            assert not data
            return [None] * self.rows
        source = Bytes(data)
        valid = source.packed((self.rows + 7) // 8 * 8, 1) if self.nulls else [1] * self.rows
        assert sum(valid) == self.rows - self.nulls
        values = iter(self.decode(source, self.rows - self.nulls))
        source.end()
        return [next(values) if mark else None for mark in valid[: self.rows]]

    def decode(self, source: Bytes, count: int) -> list:
        column = self.column
        match self.encoding:
            case 0:
                return column.values(source, count)
            case 1:
                text = column.type == VARCHAR
                return [source.take(len(source.data) - source.at) if text else column.value(source)] * count
            case 2:
                runs, bits = source.u32(), source.u8()
                lengths = source.packed(runs, bits)
                values = column.values(source, runs)
                return [value for value, more in zip(values, lengths, strict=True) for _ in range(more + 1)]
            case 3:
                base, bits = column.value(source), source.u8()
                low = source.packed(count, min(bits, 64))
                high = source.packed(count, max(bits - 64, 0))
                return [base + a + (b << 64) for a, b in zip(low, high, strict=True)]
            case 4:
                entries = column.values(source, source.u32())
                return [entries[code] for code in source.packed(count, source.u8())]
        raise ValueError(self.encoding)


class Table:
    def __init__(self, source: Bytes):
        self.name = source.text().decode()
        self.rows = source.u64()
        self.columns = [Column(source) for _ in range(source.u32())]
        self.segments = [
            Segment(source, column, min(GROUP, self.rows - begin))
            for begin in range(0, self.rows, GROUP)
            for column in self.columns
        ]
        self.data = [[] for _ in self.columns]


def read(path: Path) -> list[Table]:
    data = path.read_bytes()
    assert data[:8] == b"\x89QRY\r\n\x1a\n"
    assert struct.unpack("<II", data[8:16]) == (1, crc32c(data[:12]))
    length, checksum, magic = struct.unpack("<II8s", data[-16:])
    assert magic == b"\r\nQRYEND"
    begin = len(data) - 16 - length
    assert checksum == crc32c(data[begin:-12])
    source = Bytes(data[begin:-16])
    tables = [Table(source) for _ in range(source.u32())]
    source.end()
    at = 16
    for table in tables:
        for index, segment in enumerate(table.segments):
            values = segment.read(data[at : at + segment.size])
            table.data[index % len(table.columns)] += map(segment.column.shown, values)
            at += segment.size
    assert at == begin
    return tables
