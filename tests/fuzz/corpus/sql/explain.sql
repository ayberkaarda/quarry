EXPLAIN (ANALYZE, FORMAT JSON) SELECT l.s, o.v FROM l JOIN o USING (k) LEFT JOIN r ON o.id = r.k WHERE l.id < 1 + 2;
EXPLAIN (ORDERS) SELECT 1 FROM l, r, o WHERE l.k = r.k AND r.k = o.k;
EXPLAIN (FORMAT TEXT) SELECT 1;
SELECT l.id, r.t FROM l, r, o, i WHERE l.k = r.k AND r.k = o.k AND o.v = i.n AND 12 / i.k > 1 LIMIT 3;
