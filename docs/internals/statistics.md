# Statistics

Every table has them: they are collected while its rows are loaded and are stored in its file. Adding rows collects them
again for the whole table. They depend only on the rows and their order, so the same table has the same numbers on every
system. The errors below are tested against exact numbers in
[statistics_test.cpp](../../tests/unit/statistics_test.cpp).

| | How | Error |
|---|---|---|
| Rows, nulls | counted | none |
| Smallest and largest value | compared, for the column and for each row group | none; texts are cut after 64 bytes, in zone maps after 32 |
| Different values | HyperLogLog with 4,096 registers of one byte | 1.6 % on average, and hardly ever more than 6.5 %. Below about 100 values mostly none |
| Histogram | 64 parts with the same number of values, from a sample of 16,384 rows | the share of rows below a bound is wrong by at most 1.6 points in 99.99 % of all cases |
| Most common values | up to 32, counted in the same sample | the share of a value is wrong in the same way |

- Nulls count for none of them except their own number. NaN is one value above all others, and `-0.0` is the same value
  as `0.0`.
- Every row has the same chance to be in the sample. With 16,384 rows or fewer all of them are in it, and the histogram
  and the common values are exact.
- The errors of the sample come from its size alone, not from the size of the table: a share has a standard deviation
  of at most 0.5 / √16,384 = 0.4 points, and the table gives four times that. With nulls the sample has fewer values, and
  the errors grow accordingly.
- If more than 16,384 rows are almost all null, the sample may have no value at all. Then there is no histogram and no
  common value, and only the counts and the zone maps say something about the others.
- A value is listed as common if it was in the sample more than once and at least a quarter more often than the
  average, or if the table is small enough and has at most 32 different values. A text of more than 64 bytes is never
  listed. A value that comes in less than about one of 5,000 rows can be missing by chance.
- Different values are estimated from the registers as in O. Ertl, *New cardinality estimation algorithms for HyperLogLog
  sketches*, 2017. The estimate needs no table of corrections and no switch to another method for small numbers.
- Values of different columns are treated as if they had nothing to do with each other. There are no statistics for
  pairs of columns.
