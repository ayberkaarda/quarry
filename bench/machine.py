"""What a page with measurements says about the machine."""

import os
import platform
import statistics
import subprocess
import sys
import time
from datetime import date

import duckdb
from storage import memory, processor

from engine import binary


def busy_seconds() -> tuple[float, float]:
    """Seconds of all processors since the start, and how many of them they had nothing to do."""
    if sys.platform == "win32":
        import ctypes

        idle, kernel, user = (ctypes.c_uint64() for _ in range(3))
        # The time of the kernel has the idle time in it.
        ctypes.windll.kernel32.GetSystemTimes(ctypes.byref(idle), ctypes.byref(kernel), ctypes.byref(user))
        return (kernel.value + user.value) / 1e7, idle.value / 1e7
    with open("/proc/stat", encoding="ascii") as file:
        numbers = [int(number) for number in file.readline().split()[1:9]]
    return sum(numbers) / 100, (numbers[3] + numbers[4]) / 100


def load(seconds: float = 10) -> float:
    """How much of all processors others use now, in percent."""
    all_before, idle_before = busy_seconds()
    time.sleep(seconds)
    all_after, idle_after = busy_seconds()
    return 100 * (1 - (idle_after - idle_before) / (all_after - all_before))


class Quiet:
    """Measures only while other programs leave the machine alone.

    A desktop without work uses 4 to 11 % of this processor, so 15 % is the most that is accepted. The load is
    looked at before and after each measurement, never at the times that came out: a measurement with too much
    load on either side is thrown away and made again.
    """

    LIMIT = 15
    WINDOW = 2  # seconds

    def __init__(self) -> None:
        # Seconds of waiting in all. Then there is no page, and an error.
        self.patience = float(os.environ.get("QUARRY_PATIENCE", "3600"))
        self.loads: list[float] = []
        self.repeated = 0
        self.last: float | None = None
        self.looked = 0.0

    def wait(self) -> None:
        if time.monotonic() - self.looked > self.WINDOW:
            self.last = None  # something else was done since then
        while self.last is None or self.last > self.LIMIT:
            begin = time.monotonic()
            self.look()
            self.patience -= time.monotonic() - begin
            self.give_up_late()

    def look(self) -> None:
        self.last = load(self.WINDOW)
        self.looked = time.monotonic()

    def give_up_late(self) -> None:
        if self.patience < 0:
            sys.exit(
                f"gave up: other programs use too much of the processor, {self.last:.0f} % now. "
                f"{len(self.loads)} measurements were good, and {self.repeated} were disturbed."
            )

    def __call__(self, work):
        """What `work` returns, from a time when nobody else did much."""
        while True:
            self.wait()
            before = self.last
            begin = time.monotonic()
            result = work()
            self.look()
            if self.last <= self.LIMIT:
                self.loads.append(max(before, self.last))
                return result
            self.repeated += 1
            self.patience -= time.monotonic() - begin
            self.give_up_late()

    def __str__(self) -> str:
        return (
            f"Other programs used at most {self.LIMIT} % of the processor before and after each of the "
            f"{len(self.loads)} measurements, with a median of {statistics.median(self.loads):.0f} %. "
            f"{self.repeated} with more than that were made again."
        )


def compiler() -> str:
    return "MSVC 14.44 with /O2" if sys.platform == "win32" else "Clang 23 with -O3"


def description(quiet: Quiet) -> str:
    version = subprocess.run([binary(), "--version"], capture_output=True, text=True, check=True)
    return (
        f"{processor()} with {os.cpu_count()} threads, {memory()}, {platform.system()} {platform.release()}. "
        f"{version.stdout.strip()}, built by {compiler()}, DuckDB {duckdb.__version__}, "
        f"{date.today().isoformat()}. {quiet}"
    )
