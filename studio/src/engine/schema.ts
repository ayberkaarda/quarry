// Checks a value against a JSON schema, as far as schema/plan.schema.json uses the language of schemas.

export interface Schema {
  $ref?: string;
  $defs?: Record<string, Schema>;
  type?: string;
  const?: unknown;
  enum?: unknown[];
  anyOf?: Schema[];
  minimum?: number;
  maximum?: number;
  items?: Schema;
  properties?: Record<string, Schema>;
  required?: string[];
  additionalProperties?: boolean;
}

/** What this file knows. A keyword that it does not know would be ignored silently, so a test looks for one. */
export const knownKeywords: readonly string[] = [
  ...["$ref", "$defs", "type", "const", "enum", "anyOf", "minimum", "maximum", "items", "properties", "required"],
  ...["additionalProperties", "$schema", "title", "description"],
];

const typeOf = (value: unknown): string => {
  if (value === null) return "null";
  if (Array.isArray(value)) return "array";
  return typeof value;
};

function hasType(value: unknown, type: string): boolean {
  if (type === "integer") return Number.isSafeInteger(value);
  // JSON.parse makes 1e999 infinite.
  if (type === "number") return Number.isFinite(value);
  return typeOf(value) === type;
}

/** The first thing that does not fit, such as "steps[2].depth is no integer", or null. */
export function findMismatch(value: unknown, root: Schema): string | null {
  const definition = (reference: string): Schema => {
    const found = root.$defs?.[reference.replace("#/$defs/", "")];
    if (!found) throw new Error(`the schema has no ${reference}`);
    return found;
  };

  const check = (part: unknown, schema: Schema, path: string): string | null => {
    const name = path === "" ? "the document" : path;
    if (schema.$ref !== undefined) return check(part, definition(schema.$ref), path);
    if (schema.anyOf) {
      let problem: string | null = null;
      for (const choice of schema.anyOf) {
        const found = check(part, choice, path);
        if (found === null) return null;
        // Why it is not null says less than what is wrong with the rest.
        if (choice.type !== "null") problem ??= found;
      }
      return problem;
    }
    if (schema.const !== undefined && part !== schema.const) return `${name} is not ${JSON.stringify(schema.const)}`;
    if (schema.enum && !schema.enum.includes(part)) return `${name} is no known word`;
    if (schema.type !== undefined && !hasType(part, schema.type)) return `${name} is no ${schema.type}`;
    if (schema.minimum !== undefined && (part as number) < schema.minimum) return `${name} is too small`;
    if (schema.maximum !== undefined && (part as number) > schema.maximum) return `${name} is too large`;
    if (schema.items) {
      for (const [index, item] of (part as unknown[]).entries()) {
        const problem = check(item, schema.items, `${path}[${String(index)}]`);
        if (problem !== null) return problem;
      }
    }
    if (schema.properties) {
      const object = part as Record<string, unknown>;
      const inner = (key: string) => (path === "" ? key : `${path}.${key}`);
      for (const key of schema.required ?? []) {
        if (!Object.hasOwn(object, key)) return `${inner(key)} is missing`;
      }
      for (const [key, item] of Object.entries(object)) {
        const property = Object.hasOwn(schema.properties, key) ? schema.properties[key] : undefined;
        if (property) {
          const problem = check(item, property, inner(key));
          if (problem !== null) return problem;
        } else if (schema.additionalProperties === false) {
          return `${inner(key.slice(0, 40))} is unknown`;
        }
      }
    }
    return null;
  };
  return check(value, root, "");
}
