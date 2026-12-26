# Storage: compression and skipped segments

Measured on 2026-12-26 with quarry 0.1.0 by [bench/storage.py](../../bench/storage.py), on AMD Ryzen 5 7600 6-Core
Processor with 12 hardware threads and 31 GB of memory, Windows. The numbers are counts of bytes, segments and rows
and not times, so they are the same on every machine. `just bench-storage 0.1` writes this page again.

The tables are derived from TPC-H at scale 0.1. This is not the TPC-H benchmark, and the results cannot be compared
with published ones.

## How it was measured

Every CSV file is loaded with `COPY` into a `.qry` file. "Plain" is what the values need without an encoding: 4 or
8 bytes for a number, 16 for a long `DECIMAL`, and for a text its bytes and a packed length. "Stored" is the size
of all segments of the column, with the marks of the nulls.

The 22 queries run with `EXPLAIN ANALYZE`, and the counters of all scans are added up. A segment is one column of
one row group of 122,880 rows. Only columns that a query uses count, so unused columns make no number better.

Everything is measured twice: with the rows in the order of the generator, and with `orders` sorted by
`o_orderdate` and `lineitem` sorted by `l_shipdate`.

## Tables

| Table | Rows | CSV, bytes | Plain, bytes | Stored, bytes | Stored / plain |
| --- | ---: | ---: | ---: | ---: | ---: |
| region | 5 | 415 | 421 | 392 | 93.1 % |
| nation | 25 | 2,254 | 2,479 | 2,123 | 85.6 % |
| supplier | 1,000 | 141,766 | 145,767 | 126,294 | 86.6 % |
| customer | 15,000 | 2,457,990 | 2,486,132 | 2,068,184 | 83.2 % |
| part | 20,000 | 2,453,198 | 2,450,232 | 1,103,469 | 45.0 % |
| partsupp | 80,000 | 11,706,840 | 12,518,654 | 10,518,690 | 84.0 % |
| orders | 150,000 | 17,093,499 | 16,526,156 | 9,028,788 | 54.6 % |
| lineitem | 600,572 | 75,561,980 | 73,520,932 | 25,893,140 | 35.2 % |
| **all** | 866,602 | 109,417,942 | 107,650,773 | 48,741,080 | 45.3 % |

The file has 48,824,224 bytes. 83,144 of them are the list of tables with zone maps and statistics. With both
tables sorted it has 47,500,261 bytes.

## Columns

The last two columns are for the sorted tables.

| Column | Type | Encoding | Plain, bytes | Stored, bytes | Stored / plain | Bits per value | Sorted: encoding | Sorted: stored / plain |
| --- | --- | --- | ---: | ---: | ---: | ---: | --- | ---: |
| r_regionkey | BIGINT | frame of reference | 40 | 11 | 27.5 % | 17.6 |  |  |
| r_name | VARCHAR | plain | 41 | 41 | 100.0 % | 65.6 |  |  |
| r_comment | VARCHAR | plain | 340 | 340 | 100.0 % | 544.0 |  |  |
| n_nationkey | BIGINT | frame of reference | 200 | 25 | 12.5 % | 8.0 |  |  |
| n_name | VARCHAR | plain | 195 | 195 | 100.0 % | 62.4 |  |  |
| n_regionkey | BIGINT | frame of reference | 200 | 19 | 9.5 % | 6.1 |  |  |
| n_comment | VARCHAR | plain | 1,884 | 1,884 | 100.0 % | 602.9 |  |  |
| s_suppkey | BIGINT | frame of reference | 8,000 | 1,259 | 15.7 % | 10.1 |  |  |
| s_name | VARCHAR | plain | 18,005 | 18,005 | 100.0 % | 144.0 |  |  |
| s_address | VARCHAR | plain | 25,837 | 25,837 | 100.0 % | 206.7 |  |  |
| s_nationkey | BIGINT | frame of reference | 8,000 | 634 | 7.9 % | 5.1 |  |  |
| s_phone | VARCHAR | plain | 15,005 | 15,005 | 100.0 % | 120.0 |  |  |
| s_acctbal | DECIMAL(15,2) | frame of reference | 8,000 | 2,634 | 32.9 % | 21.1 |  |  |
| s_comment | VARCHAR | plain | 62,920 | 62,920 | 100.0 % | 503.4 |  |  |
| c_custkey | BIGINT | frame of reference | 120,000 | 26,259 | 21.9 % | 14.0 |  |  |
| c_name | VARCHAR | plain | 270,005 | 270,005 | 100.0 % | 144.0 |  |  |
| c_address | VARCHAR | plain | 387,927 | 387,927 | 100.0 % | 206.9 |  |  |
| c_nationkey | BIGINT | frame of reference | 120,000 | 9,384 | 7.8 % | 5.0 |  |  |
| c_phone | VARCHAR | plain | 225,005 | 225,005 | 100.0 % | 120.0 |  |  |
| c_acctbal | DECIMAL(15,2) | frame of reference | 120,000 | 39,384 | 32.8 % | 21.0 |  |  |
| c_mktsegment | VARCHAR | dictionary | 138,657 | 5,682 | 4.1 % | 3.0 |  |  |
| c_comment | VARCHAR | plain | 1,104,538 | 1,104,538 | 100.0 % | 589.1 |  |  |
| p_partkey | BIGINT | frame of reference | 160,000 | 37,509 | 23.4 % | 15.0 |  |  |
| p_name | VARCHAR | plain | 667,054 | 667,054 | 100.0 % | 266.8 |  |  |
| p_mfgr | VARCHAR | dictionary | 280,005 | 7,580 | 2.7 % | 3.0 |  |  |
| p_brand | VARCHAR | dictionary | 160,005 | 12,710 | 7.9 % | 5.1 |  |  |
| p_type | VARCHAR | dictionary | 421,668 | 23,175 | 5.5 % | 9.3 |  |  |
| p_size | BIGINT | frame of reference | 160,000 | 15,009 | 9.4 % | 6.0 |  |  |
| p_container | VARCHAR | dictionary | 158,905 | 15,328 | 9.6 % | 6.1 |  |  |
| p_retailprice | DECIMAL(15,2) | frame of reference | 160,000 | 42,509 | 26.6 % | 17.0 |  |  |
| p_comment | VARCHAR | plain | 282,595 | 282,595 | 100.0 % | 113.0 |  |  |
| ps_partkey | BIGINT | frame of reference | 640,000 | 150,009 | 23.4 % | 15.0 |  |  |
| ps_suppkey | BIGINT | frame of reference | 640,000 | 100,009 | 15.6 % | 10.0 |  |  |
| ps_availqty | BIGINT | frame of reference | 640,000 | 140,009 | 21.9 % | 14.0 |  |  |
| ps_supplycost | DECIMAL(15,2) | frame of reference | 640,000 | 170,009 | 26.6 % | 17.0 |  |  |
| ps_comment | VARCHAR | plain | 9,958,654 | 9,958,654 | 100.0 % | 995.9 |  |  |
| o_orderkey | BIGINT | frame of reference | 1,200,000 | 349,488 | 29.1 % | 18.6 | frame of reference | 31.3 % |
| o_custkey | BIGINT | frame of reference | 1,200,000 | 262,518 | 21.9 % | 14.0 | frame of reference | 21.9 % |
| o_orderstatus | VARCHAR | dictionary | 150,010 | 37,526 | 25.0 % | 2.0 | constant 1, run length 1 | 7.1 % |
| o_totalprice | DECIMAL(15,2) | frame of reference | 1,200,000 | 487,518 | 40.6 % | 26.0 | frame of reference | 40.6 % |
| o_orderdate | DATE | frame of reference | 600,000 | 225,010 | 37.5 % | 12.0 | run length | 2.0 % |
| o_orderpriority | VARCHAR | dictionary | 1,333,304 | 56,360 | 4.2 % | 3.0 | dictionary | 4.2 % |
| o_clerk | VARCHAR | dictionary | 2,250,010 | 217,520 | 9.7 % | 11.6 | dictionary | 9.7 % |
| o_shippriority | BIGINT | constant | 1,200,000 | 16 | 0.0 % | 0.0 | constant | 0.0 % |
| o_comment | VARCHAR | plain | 7,392,832 | 7,392,832 | 100.0 % | 394.3 | plain | 100.0 % |
| l_orderkey | BIGINT | run length 4, frame of reference 1 | 4,804,576 | 1,258,998 | 26.2 % | 16.8 | frame of reference | 31.3 % |
| l_partkey | BIGINT | frame of reference | 4,804,576 | 1,126,118 | 23.4 % | 15.0 | frame of reference | 23.4 % |
| l_suppkey | BIGINT | frame of reference | 4,804,576 | 750,760 | 15.6 % | 10.0 | frame of reference | 15.6 % |
| l_linenumber | BIGINT | frame of reference | 4,804,576 | 225,260 | 4.7 % | 3.0 | frame of reference | 4.7 % |
| l_quantity | DECIMAL(15,2) | dictionary | 4,804,576 | 452,454 | 9.4 % | 6.0 | dictionary | 9.4 % |
| l_extendedprice | DECIMAL(15,2) | frame of reference | 4,804,576 | 1,801,761 | 37.5 % | 24.0 | frame of reference | 37.5 % |
| l_discount | DECIMAL(15,2) | frame of reference | 4,804,576 | 300,331 | 6.3 % | 4.0 | frame of reference | 6.3 % |
| l_tax | DECIMAL(15,2) | frame of reference | 4,804,576 | 300,331 | 6.3 % | 4.0 | frame of reference | 6.3 % |
| l_returnflag | VARCHAR | dictionary | 600,597 | 150,208 | 25.0 % | 2.0 | constant 2, dictionary 3 | 10.2 % |
| l_linestatus | VARCHAR | dictionary | 600,597 | 75,132 | 12.5 % | 1.0 | constant 4, run length 1 | 0.0 % |
| l_shipdate | DATE | frame of reference | 2,402,288 | 900,883 | 37.5 % | 12.0 | run length | 0.5 % |
| l_commitdate | DATE | frame of reference | 2,402,288 | 900,883 | 37.5 % | 12.0 | frame of reference | 31.3 % |
| l_receiptdate | DATE | frame of reference | 2,402,288 | 900,883 | 37.5 % | 12.0 | frame of reference | 31.3 % |
| l_shipinstruct | VARCHAR | dictionary | 7,504,832 | 150,443 | 2.0 % | 2.0 | dictionary | 2.0 % |
| l_shipmode | VARCHAR | dictionary | 2,798,169 | 225,430 | 8.1 % | 3.0 | dictionary | 8.1 % |
| l_comment | VARCHAR | plain | 16,373,265 | 16,373,265 | 100.0 % | 218.1 | plain | 100.0 % |

An encoding gains nothing for 17 of 61 columns: `r_name`, `r_comment`, `n_name`, `n_comment`, `s_name`,
`s_address`, `s_phone`, `s_comment`, `c_name`, `c_address`, `c_phone`, `c_comment`, `p_name`, `p_comment`,
`ps_comment`, `o_comment`, `l_comment`. These are 75.5 % of the stored bytes. They are texts that hardly repeat as
a whole. There is no compression inside of texts.

## Skipped by the queries

"Rows not read" are rows of row groups that were skipped as a whole.

| Query | Segments skipped | Share | Rows not read | Sorted: segments skipped | Share | Rows not read |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| q01 | 0 of 35 | 0.0 % | 0.0 % | 0 of 35 | 0.0 % | 0.0 % |
| q02 | 0 of 28 | 0.0 % | 0.0 % | 0 of 28 | 0.0 % | 0.0 % |
| q03 | 0 of 30 | 0.0 % | 0.0 % | 12 of 30 | 40.0 % | 35.6 % |
| q04 | 0 of 21 | 0.0 % | 0.0 % | 3 of 21 | 14.3 % | 3.6 % |
| q05 | 0 of 35 | 0.0 % | 0.0 % | 3 of 35 | 8.6 % | 3.5 % |
| q06 | 0 of 20 | 0.0 % | 0.0 % | 12 of 20 | 60.0 % | 59.1 % |
| q07 | 0 of 37 | 0.0 % | 0.0 % | 15 of 37 | 40.5 % | 46.3 % |
| q08 | 0 of 43 | 0.0 % | 0.0 % | 3 of 43 | 7.0 % | 3.4 % |
| q09 | 0 of 43 | 0.0 % | 0.0 % | 0 of 43 | 0.0 % | 0.0 % |
| q10 | 0 of 35 | 0.0 % | 0.0 % | 11 of 35 | 31.4 % | 33.8 % |
| q11 | 0 of 15 | 0.0 % | 0.0 % | 0 of 15 | 0.0 % | 0.0 % |
| q12 | 0 of 29 | 0.0 % | 0.0 % | 15 of 29 | 51.7 % | 47.3 % |
| q13 | 0 of 7 | 0.0 % | 0.0 % | 0 of 7 | 0.0 % | 0.0 % |
| q14 | 0 of 22 | 0.0 % | 0.0 % | 16 of 22 | 72.7 % | 77.0 % |
| q15 | 0 of 44 | 0.0 % | 0.0 % | 24 of 44 | 54.5 % | 59.0 % |
| q16 | 0 of 8 | 0.0 % | 0.0 % | 0 of 8 | 0.0 % | 0.0 % |
| q17 | 0 of 28 | 0.0 % | 0.0 % | 0 of 28 | 0.0 % | 0.0 % |
| q18 | 0 of 30 | 0.0 % | 0.0 % | 0 of 30 | 0.0 % | 0.0 % |
| q19 | 0 of 34 | 0.0 % | 0.0 % | 0 of 34 | 0.0 % | 0.0 % |
| q20 | 0 of 31 | 0.0 % | 0.0 % | 12 of 31 | 38.7 % | 50.6 % |
| q21 | 0 of 59 | 0.0 % | 0.0 % | 2 of 59 | 3.4 % | 1.4 % |
| q22 | 0 of 7 | 0.0 % | 0.0 % | 0 of 7 | 0.0 % | 0.0 % |
| **all** | 0 of 641 | 0.0 % | 0.0 % | 128 of 641 | 20.0 % | 20.4 % |

Row groups have a fixed size, and at this scale `lineitem` has 5 of them and `orders` 2. The dates of the generator
are spread over the whole table. So in its order every row group has almost all dates, and no query can skip one by
date. Zone maps only help if a table is sorted, or loaded in the order of something that queries ask for.
