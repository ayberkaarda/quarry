# Version report

Checked on 2026-12-26.

| Tool | Version | Use |
|---|---|---|
| MSVC | 14.44 (Visual Studio 2022) | Windows |
| Clang, clang-tidy, clang-format | 23.1.8 | Linux, sanitizers, static analysis |
| Emscripten | 7.0.5 | browser |
| CMake, Ninja | 4.5.2, 1.13.2 | downloaded by `just setup`, with checksums |
| vcpkg | 2026.10.16 | baseline of the packages |
| Catch2 | 3.16.0 | tests; 3.16.1 was planned, but it is not in the baseline |
| CLI11 | see the baseline | command line |
| Python, uv | 3.14.11, 0.14.0 | test harness; `uv` is downloaded by `just setup` |
| DuckDB, pytest, Ruff | 2.0.1, 9.2.0, 0.17.8 | locked in `tests/oracle/uv.lock` |
| Node.js, pnpm | 26.15.1, 12.30.1 | build time of the studio; packages are locked in `studio/pnpm-lock.yaml` |
| just | 1.60.0 | command runner |
| Trivy, gitleaks | 0.77.0, 8.30.1 | CI only |

The engine itself links nothing but the standard library.
