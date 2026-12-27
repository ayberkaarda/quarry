"""Runs the four kinds of random queries one after another, and counts what came out.

`just fuzz SECONDS SEED` prints every difference that is not one on purpose, and fails if there is one.
The number of a query and the seed make the same query again: `check(SEED, NUMBER)` in its file.
"""

import subprocess
import sys
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from functools import partial
from itertools import count

import random_joins
import random_memory
import random_queries

PARTS = {
    "expressions of all types": (random_queries.check, random_queries.GOOD, 0.45),
    "joins and subqueries": (random_joins.check, random_joins.GOOD, 0.2),
    "joins of up to seven tables": (partial(random_joins.check, many=True), random_joins.GOOD, 0.15),
    "little memory": (random_memory.check, random_memory.GOOD, 0.2),
}
WORKERS = 6


def try_one(check, seed: int, number: int) -> tuple[str, str]:
    try:
        return check(seed, number)
    except subprocess.TimeoutExpired as error:
        return "no answer in time", str(error)


def main() -> int:
    seconds, seed = float(sys.argv[1]), int(sys.argv[2])
    failed = False
    with ThreadPoolExecutor(WORKERS) as pool:
        for part, (check, good, share) in PARTS.items():
            counts: Counter[str] = Counter()
            begin = time.monotonic()
            for first in count(0, 60):
                if time.monotonic() - begin > seconds * share:
                    break
                for number, (kind, text) in enumerate(
                    pool.map(partial(try_one, check, seed), range(first, first + 60)), first
                ):
                    counts[kind] += 1
                    if kind not in good:
                        failed = True
                        print(f"-- {kind}: seed {seed}, number {number}\n{text}\n", flush=True)
            print(f"{part}: {counts.total()} queries in {time.monotonic() - begin:.0f} seconds")
            for kind, number in counts.most_common():
                print(f"  {number:7} {kind}", flush=True)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
