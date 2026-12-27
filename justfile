set windows-shell := ["powershell.exe", "-NoLogo", "-NoProfile", "-Command"]

python := if os() == "windows" { "python" } else { "python3" }
native := if os() == "windows" { "windows" } else { "linux" }

# List the available recipes.
default:
    @just --list

# Download the pinned tools into tools/ and install the packages of the studio.
setup:
    {{python}} scripts/dev.py setup
    pnpm --dir studio install --frozen-lockfile

# Everything that this system can check. On Linux add `just sanitizers` and `just format`.
check: layers engine browser studio e2e oracle

# Build and test the engine and the command line. On Linux clang-tidy runs along.
engine:
    {{python}} scripts/dev.py build {{native}}

# Build and test the engine for the browser.
browser:
    {{python}} scripts/dev.py build browser

# Address, undefined-behaviour and thread sanitizers, on Linux.
[linux]
sanitizers:
    {{python}} scripts/dev.py build linux-asan
    {{python}} scripts/dev.py build linux-tsan

# Fail if a part of the engine includes a part above it.
layers:
    {{python}} scripts/check_layers.py

# Fail if clang-format would change a file, on Linux.
[linux]
format:
    git ls-files '*.cpp' '*.hpp' | xargs "$(command -v clang-format-23 || echo clang-format)" --dry-run -Werror

# Type-check, lint and test the studio.
studio:
    pnpm --dir studio types
    pnpm --dir studio lint
    pnpm --dir studio test

# Browser tests against the real engine, headless. Needs `just browser`.
e2e:
    pnpm --dir studio engine
    pnpm --dir studio exec playwright test --config src/engine/browser/playwright.config.ts
    pnpm --dir studio build
    pnpm --dir studio e2e

# Compare with DuckDB.
oracle:
    {{python}} scripts/dev.py run uv run --project tests/oracle --locked ruff check tests/oracle scripts bench
    {{python}} scripts/dev.py run uv run --project tests/oracle --locked ruff format --check tests/oracle scripts bench
    {{python}} scripts/dev.py run uv run --project tests/oracle --locked pytest -q tests/oracle

# Compare random queries with DuckDB, and with themselves with other threads and memory. Needs `just engine`.
fuzz seconds="60" seed="1":
    {{python}} scripts/dev.py run uv run --project tests/oracle --locked python tests/oracle/fuzz.py {{seconds}} {{seed}}

# Write the TypeScript types for schema/plan.schema.json.
types:
    {{python}} scripts/plan_types.py

# Write the plans of the 22 queries to tests/oracle/plans/. Needs `just engine`.
plans:
    {{python}} scripts/dev.py run uv run --project tests/oracle --locked python tests/oracle/plans.py

# Measure the constants of the cost formulas and write engine/opt/cost_constants.hpp. Needs `just engine`.
calibrate:
    {{python}} scripts/dev.py run uv run --project tests/oracle --locked python bench/calibrate.py

# Measure what the order of the joins is worth, and write docs/benchmarks/optimiser.md. Needs `just engine`.
bench-optimiser *scales="0.1 1":
    {{python}} scripts/dev.py run uv run --project tests/oracle --locked python bench/optimiser.py {{scales}}

# Measure threads, little memory and CSV files against DuckDB, and write docs/benchmarks/execution.md. Needs `just engine`.
bench-execution scale="1":
    {{python}} scripts/dev.py run uv run --project tests/oracle --locked python bench/execution.py {{scale}}

# Put every target of the project next to its measured value, in docs/benchmarks/README.md. After the other two.
bench-targets:
    pnpm --dir studio engine
    pnpm --dir studio build
    {{python}} scripts/dev.py run uv run --project tests/oracle --locked python bench/targets.py

# Measure compression and skipped segments, and write docs/benchmarks/storage.md. Needs `just engine`.
bench-storage scale="0.1":
    {{python}} scripts/dev.py run uv run --project tests/oracle --locked python bench/storage.py {{scale}}
