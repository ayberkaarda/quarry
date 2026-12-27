"""What a page with measurements says about the machine."""

import os
import platform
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


def compiler() -> str:
    return "MSVC 14.44 with /O2" if sys.platform == "win32" else "Clang 23 with -O3"


def description(before: float) -> str:
    version = subprocess.run([binary(), "--version"], capture_output=True, text=True, check=True)
    return (
        f"{processor()} with {os.cpu_count()} threads, {memory()}, {platform.system()} {platform.release()}. "
        f"{version.stdout.strip()}, built by {compiler()}, DuckDB {duckdb.__version__}, "
        f"{date.today().isoformat()}. Other programs used {before:.0f} % of the processor before it "
        f"began, and {load():.0f} % after its end."
    )
