import type { SampleQuery } from "./engine/api.ts";
import known from "./engine/sample-queries.json" with { type: "json" };

const part = (region: string) => `  SELECT * FROM (
    SELECT '${region}' AS region,
           k.instrument, count(*) AS plays
    FROM plays p
    JOIN tracks t
      ON t.track_id = p.track_id
    JOIN stations s
      ON s.station_id = p.station_id
    JOIN credits k
      ON k.track_id = t.track_id
    WHERE t.release_year = 2026
      AND s.region = '${region}'
    GROUP BY k.instrument
    HAVING count(*) > 100
    ORDER BY plays DESC LIMIT 3
  ) ${region.toLowerCase()}`;

/** A plan with about ninety steps, to see what a large one looks like. */
const everyRegion: SampleQuery = {
  id: "every-region",
  shows: "wrong estimate",
  sql: `SELECT r.*, r.plays / n.stations
         AS plays_per_station
FROM (
${["Coast", "Valley", "Plain", "Hills", "Islands"].map(part).join("\n  UNION ALL\n")}
) r
JOIN (
  SELECT region, count(*) AS stations
  FROM stations GROUP BY region
) n ON n.region = r.region
ORDER BY plays_per_station DESC;`,
};

const all = known as SampleQuery[];
/** Where the page begins: the plan that is worth asking about. */
export const firstSample = "instruments";
export const samples: readonly SampleQuery[] = [
  ...all.filter((sample) => sample.id === firstSample),
  everyRegion,
  ...all.filter((sample) => sample.id !== firstSample),
];
