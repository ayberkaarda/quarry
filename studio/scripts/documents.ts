// Writes the plans in src/testing/documents, which the tests compare with what the page says about them.
import { writeFileSync } from "node:fs";
import { join } from "node:path";
import { withoutExplain } from "../src/plan/normalise.ts";
import type { PlanDocument } from "../src/plan/types.ts";
import { firstSample, samples } from "../src/samples.ts";
import { middleOf, withSample } from "./native.ts";

const query = (id: string) => samples.find((sample) => sample.id === id)?.sql ?? "";
const main = query(firstSample);

/** More tables than can be tried in all orders. */
const tables = Array.from({ length: 13 }, (_, index) => `s${String(index)}`);

/** Every kind of join and of step, and where estimates and limits meet. */
const steps = {
  "inner join": "SELECT count(*) FROM tracks t JOIN plays p ON p.track_id = t.track_id",
  "inner join, conditions": "SELECT count(*) FROM stations a JOIN stations b ON a.station_id < b.station_id",
  "left join": "SELECT count(*) FROM tracks t LEFT JOIN plays p ON p.track_id = t.track_id",
  "right join": "SELECT count(*) FROM plays p RIGHT JOIN stations s ON s.station_id = p.station_id",
  "full join": "SELECT count(*) FROM tracks t FULL JOIN credits k ON k.track_id = t.track_id AND k.instrument = 'flute'",
  "semi join": "SELECT count(*) FROM tracks t WHERE EXISTS (SELECT 1 FROM plays p WHERE p.track_id = t.track_id)",
  "semi join, no key": "SELECT count(*) FROM tracks t WHERE EXISTS (SELECT 1 FROM plays p WHERE p.seconds > 100000)",
  "semi join, IN": "SELECT count(*) FROM tracks t WHERE t.track_id IN (SELECT track_id FROM credits WHERE instrument = 'harp')",
  "anti join": "SELECT count(*) FROM tracks t WHERE NOT EXISTS (SELECT 1 FROM plays p WHERE p.track_id = t.track_id)",
  "anti join, NOT IN": "SELECT count(*) FROM tracks t WHERE t.track_id NOT IN (SELECT track_id FROM credits WHERE instrument = 'harp')",
  "mark join": `SELECT count(*) FROM tracks t
WHERE EXISTS (SELECT 1 FROM credits k WHERE k.track_id = t.track_id AND k.instrument = 'harp') OR t.release_year = 2026`,
  "mark join, IN": `SELECT count(*) FROM tracks t
WHERE t.track_id IN (SELECT track_id FROM credits WHERE instrument = 'harp') OR t.release_year = 2026`,
  "single join": "SELECT t.title, (SELECT count(*) FROM credits k WHERE k.track_id = t.track_id) AS n FROM tracks t ORDER BY n DESC",
  "single join, no key": "SELECT count(*) FROM stations s WHERE s.station_id > (SELECT avg(station_id) FROM stations)",
  "cross join": "SELECT count(*) FROM stations a CROSS JOIN tracks b",
  "union": "SELECT region FROM stations UNION ALL SELECT genre FROM tracks",
  "distinct": "SELECT DISTINCT region FROM stations ORDER BY region",
  "filter": "SELECT region, count(*) AS c FROM stations GROUP BY region HAVING count(*) > 5",
  "one row": "SELECT 1 AS a",
  "limit": "SELECT * FROM plays p JOIN stations s ON s.station_id = p.station_id LIMIT 10",
  "limit, large side": `SELECT p.seconds FROM plays p
JOIN (SELECT t.track_id, k.musician FROM tracks t JOIN credits k ON k.track_id = t.track_id WHERE k.instrument = 'flute') x
  ON x.track_id = p.track_id LIMIT 10`,
  "limit, union": "SELECT region FROM stations UNION ALL SELECT genre FROM tracks LIMIT 3",
  "limit, not reached": "SELECT * FROM stations LIMIT 100",
  "limit, nothing": "SELECT * FROM stations LIMIT 0",
  "limit, offset": "SELECT * FROM stations LIMIT 10 OFFSET 5",
  "offset": "SELECT * FROM stations OFFSET 5",
  "offset, behind the end": "SELECT * FROM stations OFFSET 100",
  "limit, all rows": "SELECT * FROM stations LIMIT 40",
  "limit, one part whole": "SELECT name FROM stations UNION ALL SELECT title FROM tracks LIMIT 50",
  "too many orders": `SELECT count(*) FROM plays p, ${tables.map((table) => `stations ${table}`).join(", ")}
WHERE s0.region = 'Coast' AND s12.name = 'x' AND p.station_id = s0.station_id
  AND ${tables.slice(1).map((table, index) => `s${String(index)}.station_id = ${table}.station_id`).join(" AND ")}`,
  "top": "SELECT * FROM stations ORDER BY name LIMIT 10",
  "top, offset": "SELECT * FROM stations ORDER BY name LIMIT 10 OFFSET 5",
  "no rows": `SELECT count(*) FROM tracks t JOIN credits k ON k.track_id = t.track_id
WHERE t.genre = 'folk' AND k.musician = 'Nobody'`,
  "same names": `SELECT count(*) FROM plays a JOIN stations b ON b.station_id = a.station_id JOIN tracks c ON c.track_id = a.track_id
WHERE a.seconds > (SELECT avg(b.seconds) FROM plays b JOIN credits a ON a.track_id = b.track_id)`,
} as const;

withSample((plan) => {
  const write = (name: string, value: unknown) => {
    writeFileSync(join(import.meta.dirname, "../src/testing/documents", `${name}.json`), `${JSON.stringify(value)}\n`);
  };
  const one = ["--threads", "1"];
  const usual = (sql: string, ...options: string[]) => withoutExplain(middleOf(7, () => plan(sql, ...one, ...options)));
  write("instruments", usual(main));
  write("instruments-forced", usual(main, "--order", "((p s) (k t))"));
  write("large", usual(query("every-region")));
  write("no-rows", usual(main.replace("Coast", "Cost")));
  write("file-8-workers", plan(main, "--threads", "8"));
  write("file-spill", plan(main, ...one, "--memory", "1MB"));

  // Without what the rules did, which is the largest part and not what these are for.
  const small = ({ decisions, ...others }: PlanDocument): PlanDocument => ({
    ...others,
    syntax: [],
    decisions: { ...decisions, written: [], rules: [] },
  });
  write("steps", Object.fromEntries(Object.entries(steps).map(([name, sql]) => [name, small(withoutExplain(plan(sql, ...one)))])));
});
