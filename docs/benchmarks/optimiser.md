# What the order of the joins is worth

Written by `just bench-optimiser` and not by hand. The queries are derived from TPC-H, and these are no official
results. *Before* has the joins in the order of the query, with every other rule on. *After* is what runs without
any option. Each time is the median of 7 runs with the fastest and the slowest one behind it. A run before each of
them warms the cache, and the two plans take turns. Reading the clock for each step is part of the time, and the
time of the optimiser is not: it has a column of its own.

AMD Ryzen 5 7600 6-Core Processor with 12 threads, 31 GB, Windows 11. quarry 1.0.0, built by MSVC 14.44 with /O2,
DuckDB 2.0.1, 2026-12-28. Other programs used at most 15 % of the processor before and after each of the 320
measurements, with a median of 11 %. 25 with more than that were made again. The queries run on one thread.

*Rows out of joins* is the sum over all joins of a plan. The *q-error* is the larger one of estimated / actual and
actual / estimated rows, so 1 is exact. The *level* of a join is how many joins are on the longest way below it,
with itself. Errors multiply from level to level.

## Scale 0.1

- The same plan in both, so any difference is noise (here up to 3 %): Q1, Q4, Q6, Q12, Q13, Q16, Q19, Q20.
- Slower by more than 5 %: none.
- Faster by more than 5 %: Q2 (0.33), Q3 (0.64), Q5 (0.53), Q7 (0.33), Q8 (0.37), Q9 (0.32), Q10 (0.82), Q11
(0.62), Q14 (0.86), Q17 (0.93), Q18 (0.36), Q21 (0.58).
- More rows out of joins than before: Q10.

|  | before, ms | after, ms | after / before | optimiser, ms | rows out of joins, before | after | largest q-error |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Q1 | 61.7 (61.2 to 66.3) | 61.4 (60.7 to 62.6) | 1.00 | 0.04 | 0 | 0 | - |
| Q2 | 22.2 (21.7 to 22.4) | 7.2 (7.0 to 7.4) | 0.33 | 0.25 | 250,030 | 17,245 | 44.0 |
| Q3 | 35.2 (34.9 to 35.9) | 22.3 (22.1 to 22.7) | 0.64 | 0.10 | 18,545 | 18,545 | 9.9 |
| Q4 | 25.7 (24.6 to 28.3) | 25.4 (25.0 to 28.8) | 0.99 | 0.06 | 5,093 | 5,093 | 1.0 |
| Q5 | 50.6 (50.2 to 51.2) | 26.6 (25.9 to 27.2) | 0.53 | 0.15 | 123,496 | 116,346 | 1.2 |
| Q6 | 11.8 (11.6 to 13.1) | 12.2 (11.6 to 12.7) | 1.03 | 0.02 | 0 | 0 | - |
| Q7 | 77.5 (75.1 to 79.7) | 25.5 (25.2 to 26.3) | 0.33 | 0.16 | 731,691 | 28,248 | 1.1 |
| Q8 | 66.3 (65.8 to 68.0) | 24.6 (24.3 to 24.9) | 0.37 | 0.32 | 157,483 | 8,194 | 1.2 |
| Q9 | 129.7 (126.7 to 131.7) | 41.3 (41.1 to 44.0) | 0.32 | 0.17 | 1,203,640 | 129,640 | 3.6 |
| Q10 | 31.3 (30.9 to 33.6) | 25.6 (25.3 to 26.3) | 0.82 | 0.14 | 28,555 | 34,317 | 2.1 |
| Q11 | 9.7 (9.6 to 9.9) | 6.1 (5.8 to 6.2) | 0.62 | 0.12 | 171,716 | 11,816 | 1.2 |
| Q12 | 18.4 (18.1 to 18.5) | 18.0 (17.5 to 18.2) | 0.98 | 0.09 | 3,155 | 3,155 | 2.1 |
| Q13 | 35.2 (34.5 to 36.5) | 34.9 (34.2 to 39.0) | 0.99 | 0.07 | 153,318 | 153,318 | 1.0 |
| Q14 | 15.2 (15.0 to 15.7) | 13.1 (12.9 to 13.6) | 0.86 | 0.06 | 7,630 | 7,630 | 1.1 |
| Q15 | 25.1 (24.1 to 26.4) | 24.8 (24.3 to 25.9) | 0.99 | 0.10 | 2,000 | 1,001 | 1.0 |
| Q16 | 7.8 (7.7 to 8.0) | 7.6 (7.5 to 8.2) | 0.97 | 0.09 | 23,279 | 23,279 | 1.0 |
| Q17 | 30.2 (29.2 to 32.4) | 28.0 (27.2 to 28.6) | 0.93 | 0.07 | 1,110 | 61 | 4.8 |
| Q18 | 101.3 (100.1 to 103.1) | 36.0 (35.7 to 36.3) | 0.36 | 0.10 | 750,607 | 45 | 9.8 |
| Q19 | 20.5 (20.5 to 21.2) | 20.3 (19.9 to 21.2) | 0.99 | 0.12 | 10 | 10 | 2.5 |
| Q20 | 21.4 (20.8 to 22.0) | 21.8 (21.4 to 22.8) | 1.02 | 0.12 | 1,566 | 1,566 | 1.6 |
| Q21 | 126.2 (124.8 to 130.1) | 73.4 (73.0 to 80.1) | 0.58 | 0.17 | 580,061 | 20,559 | 2.1 |
| Q22 | 8.7 (8.4 to 9.1) | 8.9 (8.5 to 9.5) | 1.02 | 0.10 | 4,756 | 2,720 | 1.1 |
| **all** | 931.4 | 565.1 | 0.61 | 2.63 | 4,217,741 | 582,788 |  |

Geometric mean of after / before: 0.70.

### Q-error of the joins at scale 0.1

| level | joins | median | 90 % are below | largest |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 26 | 1.07 | 2.5 | 9.8 |
| 2 | 17 | 1.24 | 9.8 | 9.9 |
| 3 | 10 | 1.36 | 3.6 | 5.5 |
| 4 | 5 | 1.16 | 3.6 | 3.6 |
| 5 | 4 | 1.22 | 44.0 | 44.0 |
| 6 | 2 | 22.58 | 44.0 | 44.0 |
| 7 | 1 | 44.00 | 44.0 | 44.0 |

## Scale 1

- The same plan in both, so any difference is noise (here up to 2 %): Q1, Q4, Q6, Q12, Q13, Q16, Q19, Q20.
- Slower by more than 5 %: none.
- Faster by more than 5 %: Q2 (0.08), Q3 (0.75), Q5 (0.64), Q7 (0.33), Q8 (0.16), Q9 (0.07), Q11 (0.61), Q14
(0.91), Q17 (0.91), Q18 (0.37), Q21 (0.50).
- More rows out of joins than before: Q10.

|  | before, ms | after, ms | after / before | optimiser, ms | rows out of joins, before | after | largest q-error |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Q1 | 606.3 (602.5 to 619.5) | 607.6 (605.3 to 611.3) | 1.00 | 0.04 | 0 | 0 | - |
| Q2 | 818.9 (791.2 to 834.2) | 69.2 (68.7 to 70.8) | 0.08 | 0.25 | 9,236,220 | 168,308 | 460.0 |
| Q3 | 285.4 (283.9 to 290.0) | 213.4 (210.5 to 218.7) | 0.75 | 0.10 | 177,645 | 177,645 | 10.1 |
| Q4 | 201.2 (199.3 to 217.2) | 202.1 (201.3 to 207.5) | 1.00 | 0.07 | 52,523 | 52,523 | 1.0 |
| Q5 | 436.2 (433.8 to 442.3) | 278.8 (273.5 to 281.2) | 0.64 | 0.16 | 1,217,831 | 1,147,367 | 1.0 |
| Q6 | 118.2 (117.4 to 120.5) | 117.7 (117.2 to 119.3) | 1.00 | 0.02 | 0 | 0 | - |
| Q7 | 775.7 (761.5 to 799.6) | 252.2 (250.7 to 258.3) | 0.33 | 0.17 | 7,319,724 | 287,628 | 1.0 |
| Q8 | 1684.5 (1676.7 to 1714.3) | 265.9 (262.2 to 271.8) | 0.16 | 0.32 | 14,609,852 | 78,285 | 1.1 |
| Q9 | 5976.3 (5907.0 to 6043.3) | 423.7 (421.8 to 433.3) | 0.07 | 0.19 | 107,917,616 | 1,287,616 | 1.5 |
| Q10 | 258.4 (257.4 to 271.6) | 248.6 (244.2 to 262.0) | 0.96 | 0.15 | 286,479 | 344,115 | 2.0 |
| Q11 | 85.5 (84.6 to 90.6) | 52.3 (51.7 to 52.4) | 0.61 | 0.16 | 1,693,178 | 93,970 | 1.0 |
| Q12 | 179.6 (177.2 to 182.1) | 179.0 (177.1 to 180.2) | 1.00 | 0.09 | 30,988 | 30,988 | 2.1 |
| Q13 | 428.2 (420.6 to 438.4) | 423.9 (421.3 to 430.6) | 0.99 | 0.07 | 1,533,923 | 1,533,923 | 1.0 |
| Q14 | 141.2 (140.2 to 143.4) | 127.9 (126.9 to 129.0) | 0.91 | 0.06 | 75,983 | 75,983 | 1.0 |
| Q15 | 255.8 (249.1 to 257.4) | 254.7 (249.1 to 261.2) | 1.00 | 0.10 | 20,000 | 10,001 | 1.0 |
| Q16 | 71.1 (70.8 to 71.3) | 70.8 (70.0 to 71.6) | 1.00 | 0.10 | 236,598 | 236,598 | 1.0 |
| Q17 | 372.5 (365.8 to 396.7) | 340.3 (336.4 to 352.6) | 0.91 | 0.08 | 12,176 | 791 | 3.6 |
| Q18 | 1007.4 (1004.2 to 1012.0) | 375.6 (372.3 to 383.1) | 0.37 | 0.10 | 7,501,614 | 513 | 5.7 |
| Q19 | 201.6 (200.4 to 204.1) | 201.9 (199.6 to 204.8) | 1.00 | 0.13 | 121 | 121 | 2.1 |
| Q20 | 222.7 (221.9 to 228.3) | 226.5 (225.0 to 232.0) | 1.02 | 0.13 | 17,614 | 17,614 | 1.5 |
| Q21 | 1294.7 (1288.6 to 1352.1) | 646.0 (640.1 to 650.1) | 0.50 | 0.20 | 5,775,308 | 182,073 | 1.9 |
| Q22 | 67.7 (67.1 to 69.2) | 67.6 (66.8 to 68.5) | 1.00 | 0.12 | 48,399 | 28,172 | 1.1 |
| **all** | 15489.3 | 5645.8 | 0.36 | 2.80 | 157,763,792 | 5,754,234 |  |

Geometric mean of after / before: 0.60.

### Q-error of the joins at scale 1

| level | joins | median | 90 % are below | largest |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 26 | 1.02 | 2.1 | 5.7 |
| 2 | 17 | 1.08 | 5.7 | 10.1 |
| 3 | 10 | 1.23 | 2.0 | 3.2 |
| 4 | 5 | 1.08 | 1.9 | 1.9 |
| 5 | 4 | 1.08 | 460.0 | 460.0 |
| 6 | 2 | 230.53 | 460.0 | 460.0 |
| 7 | 1 | 460.00 | 460.0 | 460.0 |

## Time of the optimiser

Tables of 100 rows, and every join has a key. An order that only exchanges the sides of a join does not count. With
more than 12 tables the greedy search takes over, and the order of the query stays if that is cheaper. The times
are those of EXPLAIN, which also lists the 20 cheapest orders. A query that only runs does not need the list.

| shape | tables | algorithm | orders | optimiser, ms |
| --- | ---: | --- | ---: | ---: |
| chain | 4 | dynamic programming | 5 | 0.04 |
| chain | 8 | dynamic programming | 429 | 0.18 |
| chain | 12 | dynamic programming | 58,786 | 2.69 |
| chain | 13 | as written | 2 | 0.21 |
| star | 4 | dynamic programming | 6 | 0.04 |
| star | 8 | dynamic programming | 5,040 | 0.20 |
| star | 12 | dynamic programming | 39,916,800 | 3.78 |
| star | 13 | as written | 2 | 0.20 |
| clique | 4 | dynamic programming | 15 | 0.06 |
| clique | 8 | dynamic programming | 135,135 | 0.88 |
| clique | 12 | dynamic programming | 13,749,310,575 | 75.62 |
| clique | 13 | greedy search | 2 | 0.46 |
