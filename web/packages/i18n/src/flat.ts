export interface Nested {
  readonly [key: string]: string | Nested;
}

/** `{ deck: { title } }` as `deck.title`: the framework's own does it on the server only. */
export const flat = (from: Nested, prefix = ''): [string, string][] =>
  Object.entries(from).flatMap(([key, value]): [string, string][] =>
    typeof value === 'string' ? [[prefix + key, value]] : flat(value, `${prefix}${key}.`),
  );
