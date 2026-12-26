explain with w as (select id, k as key, s from o) select a.key, b.id from w as a join w as b using (key);
explain select case when s like 'x%' then cast(v as varchar) || '''' end, extract(year from date '2026-01-02' + id), sum(distinct v) from o group by 1, 2;
explain analyze select 1;
