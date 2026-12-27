import type { SampleQuery } from "./api.ts";
import queries from "./sample-queries.json";

/** Queries for the tables of `openSample`. tests/oracle compares their results with DuckDB. */
export const sampleQueries = queries as readonly SampleQuery[];
