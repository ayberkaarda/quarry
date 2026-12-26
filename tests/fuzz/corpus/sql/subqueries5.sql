select id from o where exists (select 1 from i where i.k = o.k and i.n in (select c.n from clean as c where c.k = o.k));
select id from o where exists (select 1 from (select count(*) as c from i where i.k = o.k) as d where c = 0) order by id;
select id from o where exists (select 1 from (select count(*) as c from i where i.k = o.k) as d, clean where c = 0);
select o.id from o left join i on exists (select 1 from clean as c where c.k = o.k and c.n = i.n);
