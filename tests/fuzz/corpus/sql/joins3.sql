select t, x from (select t from r where false) as e full join (select 0 as x union all select 1) as z on 10 / x = length(t);
select id, k from (select id from l limit 1) as q full join (select k from r) as r on id = k;
select id from (select id from l limit 1) as q union all select k from r;
with w as (select id from l limit 1) select id from w union all select id from w;
select id, (select c from (select count(*) as c from r where r.k = l.k having count(*) >= 0 and count(*) < 9) as q where c >= 0 and c < 5) from l;
