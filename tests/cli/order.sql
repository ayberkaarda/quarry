create table a as select 1 as x;
create table b as select 1 as x;
.order (b a)
explain select 1 from a, b where a.x = b.x;
.order
.order (a b)
explain select 1 from a, b where a.x = b.x;
