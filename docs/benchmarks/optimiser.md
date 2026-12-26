# What the order of the joins is worth

Written by `just bench-optimiser` and not by hand. The queries are derived from TPC-H, and these are no official
results. *Before* has the joins in the order of the query, with every other rule on. *After* is what runs without
any option. Each time is the median of 7 runs with the fastest and the slowest one behind it. A run before each of
them warms the cache, and the two plans take turns. Reading the clock for each step is part of the time, and the
time of the optimiser is not: it has a column of its own.

AMD Ryzen 5 7600 6-Core Processor, 31 GB, Windows 11, one thread. quarry 0.1.0, 2026-12-26.

*Rows out of joins* is the sum over all joins of a plan. The *q-error* is the larger one of estimated / actual and
actual / estimated rows, so 1 is exact. The *level* of a join is how many joins are on the longest way below it,
with itself. Errors multiply from level to level.

## Scale 0.1

- The same plan in both, so any difference is noise (here up to 13 %): Q1, Q4, Q6, Q12, Q13, Q16, Q19, Q20.
- Slower by more than 5 %: Q15 (1.07).
- Faster by more than 5 %: Q2 (0.27), Q3 (0.52), Q5 (0.60), Q7 (0.26), Q8 (0.29), Q9 (0.31), Q10 (0.79), Q11
(0.55), Q14 (0.72), Q17 (0.93), Q18 (0.41), Q21 (0.67).
- More rows out of joins than before: Q10.

|  | before, ms | after, ms | after / before | optimiser, ms | rows out of joins, before | after | largest q-error |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Q1 | 84.5 (68.4 to 131.6) | 92.4 (72.9 to 112.7) | 1.09 | 0.04 | 0 | 0 | - |
| Q2 | 33.0 (28.8 to 40.3) | 8.9 (8.0 to 11.4) | 0.27 | 0.62 | 250,030 | 17,245 | 44.0 |
| Q3 | 49.7 (45.8 to 62.3) | 26.0 (24.1 to 35.9) | 0.52 | 0.10 | 18,545 | 18,545 | 9.9 |
| Q4 | 32.8 (30.9 to 50.9) | 35.4 (30.3 to 45.5) | 1.08 | 0.06 | 5,093 | 5,093 | 1.0 |
| Q5 | 62.7 (59.0 to 73.8) | 37.6 (32.6 to 39.5) | 0.60 | 0.43 | 123,496 | 116,346 | 1.2 |
| Q6 | 11.9 (11.7 to 12.5) | 12.1 (11.5 to 12.4) | 1.01 | 0.02 | 0 | 0 | - |
| Q7 | 108.8 (97.3 to 139.3) | 28.1 (25.9 to 37.0) | 0.26 | 0.45 | 731,691 | 28,248 | 1.1 |
| Q8 | 79.1 (73.9 to 98.0) | 23.3 (23.1 to 29.0) | 0.29 | 0.74 | 157,483 | 8,194 | 1.2 |
| Q9 | 168.3 (153.7 to 225.5) | 52.9 (42.2 to 73.3) | 0.31 | 0.55 | 1,203,640 | 129,640 | 3.6 |
| Q10 | 50.6 (47.0 to 57.8) | 39.8 (36.2 to 44.2) | 0.79 | 0.20 | 28,555 | 34,317 | 2.1 |
| Q11 | 12.8 (10.7 to 15.0) | 7.0 (5.7 to 7.5) | 0.55 | 0.19 | 171,716 | 11,816 | 1.2 |
| Q12 | 23.3 (18.7 to 25.4) | 22.3 (17.7 to 26.7) | 0.96 | 0.09 | 3,155 | 3,155 | 2.1 |
| Q13 | 45.0 (36.1 to 47.9) | 41.7 (35.8 to 44.7) | 0.93 | 0.07 | 153,318 | 153,318 | 1.0 |
| Q14 | 21.3 (17.8 to 25.1) | 15.4 (13.8 to 20.0) | 0.72 | 0.07 | 7,630 | 7,630 | 1.1 |
| Q15 | 34.0 (27.3 to 37.4) | 36.4 (32.8 to 39.1) | 1.07 | 0.14 | 2,000 | 1,001 | 1.0 |
| Q16 | 9.3 (7.1 to 10.0) | 9.3 (8.7 to 9.5) | 1.00 | 0.17 | 23,279 | 23,279 | 1.0 |
| Q17 | 52.8 (46.8 to 56.5) | 49.2 (39.3 to 52.9) | 0.93 | 0.11 | 1,110 | 61 | 4.8 |
| Q18 | 157.3 (129.1 to 199.2) | 65.0 (51.2 to 87.5) | 0.41 | 0.19 | 750,607 | 45 | 9.8 |
| Q19 | 30.2 (24.1 to 36.0) | 26.4 (23.9 to 32.4) | 0.87 | 0.13 | 10 | 10 | 2.5 |
| Q20 | 44.8 (35.2 to 50.2) | 43.2 (30.9 to 47.8) | 0.97 | 0.12 | 1,566 | 1,566 | 1.6 |
| Q21 | 182.9 (170.4 to 210.3) | 123.4 (113.7 to 181.8) | 0.67 | 0.59 | 580,061 | 20,559 | 2.1 |
| Q22 | 10.6 (7.7 to 11.4) | 10.8 (7.4 to 12.9) | 1.02 | 0.16 | 4,756 | 2,720 | 1.1 |
| **all** | 1305.7 | 806.8 | 0.62 | 5.22 | 4,217,741 | 582,788 |  |

Geometric mean of after / before: 0.67.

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

- The same plan in both, so any difference is noise (here up to 20 %): Q1, Q4, Q6, Q12, Q13, Q16, Q19, Q20.
- Slower by more than 5 %: Q15 (1.07), Q17 (1.30), Q22 (1.10).
- Faster by more than 5 %: Q2 (0.09), Q3 (0.68), Q5 (0.57), Q7 (0.22), Q8 (0.11), Q9 (0.06), Q10 (0.72), Q11
(0.50), Q14 (0.80), Q18 (0.41), Q21 (0.51).
- More rows out of joins than before: Q10.

|  | before, ms | after, ms | after / before | optimiser, ms | rows out of joins, before | after | largest q-error |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Q1 | 1015.6 (903.8 to 1218.7) | 1001.1 (878.4 to 1112.7) | 0.99 | 0.04 | 0 | 0 | - |
| Q2 | 1362.2 (1078.2 to 1646.1) | 120.5 (99.0 to 136.7) | 0.09 | 0.91 | 9,236,220 | 168,308 | 460.0 |
| Q3 | 742.0 (598.8 to 778.9) | 505.1 (376.5 to 685.9) | 0.68 | 0.14 | 177,645 | 177,645 | 10.1 |
| Q4 | 731.5 (635.1 to 835.5) | 679.7 (664.5 to 690.7) | 0.93 | 0.08 | 52,523 | 52,523 | 1.0 |
| Q5 | 1161.6 (834.6 to 1365.6) | 663.9 (477.4 to 722.4) | 0.57 | 0.65 | 1,217,831 | 1,147,367 | 1.0 |
| Q6 | 445.1 (270.7 to 517.1) | 471.0 (274.6 to 637.8) | 1.06 | 0.03 | 0 | 0 | - |
| Q7 | 1436.6 (1089.4 to 8790.3) | 314.1 (254.8 to 682.7) | 0.22 | 0.49 | 7,319,724 | 287,628 | 1.0 |
| Q8 | 2245.4 (2153.8 to 2500.2) | 256.9 (246.9 to 320.0) | 0.11 | 0.76 | 14,609,852 | 78,285 | 1.1 |
| Q9 | 7318.6 (7133.0 to 10947.7) | 445.7 (435.6 to 591.7) | 0.06 | 0.47 | 107,917,616 | 1,287,616 | 1.5 |
| Q10 | 441.4 (374.8 to 543.4) | 317.2 (271.0 to 424.0) | 0.72 | 0.21 | 286,479 | 344,115 | 2.0 |
| Q11 | 132.7 (106.3 to 153.0) | 66.5 (57.0 to 79.6) | 0.50 | 0.17 | 1,693,178 | 93,970 | 1.0 |
| Q12 | 222.3 (205.9 to 258.3) | 216.0 (194.7 to 256.1) | 0.97 | 0.09 | 30,988 | 30,988 | 2.1 |
| Q13 | 438.7 (392.6 to 584.9) | 415.0 (396.5 to 647.6) | 0.95 | 0.09 | 1,533,923 | 1,533,923 | 1.0 |
| Q14 | 196.8 (177.8 to 210.8) | 158.3 (139.0 to 193.0) | 0.80 | 0.05 | 75,983 | 75,983 | 1.0 |
| Q15 | 293.3 (260.3 to 353.5) | 313.1 (272.4 to 373.1) | 1.07 | 0.09 | 20,000 | 10,001 | 1.0 |
| Q16 | 71.2 (61.7 to 82.8) | 74.0 (60.6 to 81.2) | 1.04 | 0.13 | 236,598 | 236,598 | 1.0 |
| Q17 | 651.3 (441.3 to 875.0) | 847.6 (598.4 to 982.9) | 1.30 | 0.08 | 12,176 | 791 | 3.6 |
| Q18 | 2188.9 (1688.3 to 2667.2) | 905.7 (589.8 to 1039.5) | 0.41 | 0.19 | 7,501,614 | 513 | 5.7 |
| Q19 | 437.6 (364.0 to 510.6) | 389.3 (336.0 to 507.8) | 0.89 | 0.17 | 121 | 121 | 2.1 |
| Q20 | 454.4 (379.5 to 643.9) | 546.2 (384.2 to 667.4) | 1.20 | 0.13 | 17,614 | 17,614 | 1.5 |
| Q21 | 2427.2 (2280.4 to 3092.4) | 1226.3 (1192.7 to 1796.6) | 0.51 | 0.55 | 5,775,308 | 182,073 | 1.9 |
| Q22 | 89.1 (76.0 to 132.5) | 98.0 (77.0 to 115.8) | 1.10 | 0.15 | 48,399 | 28,172 | 1.1 |
| **all** | 24503.6 | 10031.2 | 0.41 | 5.66 | 157,763,792 | 5,754,234 |  |

Geometric mean of after / before: 0.57.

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
| chain | 4 | dynamic programming | 5 | 0.10 |
| chain | 8 | dynamic programming | 429 | 0.87 |
| chain | 12 | dynamic programming | 58,786 | 5.81 |
| chain | 13 | as written | 2 | 0.19 |
| star | 4 | dynamic programming | 6 | 0.07 |
| star | 8 | dynamic programming | 5,040 | 0.72 |
| star | 12 | dynamic programming | 39,916,800 | 9.76 |
| star | 13 | as written | 2 | 0.30 |
| clique | 4 | dynamic programming | 15 | 0.15 |
| clique | 8 | dynamic programming | 135,135 | 2.14 |
| clique | 12 | dynamic programming | 13,749,310,575 | 194.78 |
| clique | 13 | greedy search | 2 | 0.79 |
