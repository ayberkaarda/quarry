# Decisions

Small decisions that are cheap to change. Larger ones are in [adr](adr).

| Date | Decision | Reason |
|---|---|---|
| 2026-12-26 | `std::flat_map` and `std::move_only_function` are not used. | The library of MSVC 14.44 lacks the first, libc++ 23 the second. `tests/unit/features_test.cpp` compiles what is used: `expected`, `mdspan`, `print`, `format`, explicit object parameters, `if consteval`, `views::enumerate`, `ranges::to`. |
| 2026-12-26 | Clang uses libc++ on Linux too. | It is the library of the browser build, so there are two standard libraries to support and not three. |
| 2026-12-26 | Catch2 is 3.16.0 instead of 3.16.1. | It is the version in the pinned package baseline. |
| 2026-12-26 | Types, vectors and errors are in `engine/common`. | Storage and execution both need them, and dependencies only point downwards. |
| 2026-12-26 | The build is started by a Python script. | It finds Visual Studio, downloads tools with checksums and is the same for a developer and CI. |
| 2026-12-26 | One unsigned number type with two words, and a signed one that refuses to overflow. | MSVC has no `__int128`, and decimals need sums of 38 digits. |
