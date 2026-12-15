# Allow RFC 8187 extended parameters to be turned off in `parse` and `format`

`parse` always decodes extended parameters (`filename*=UTF-8''...`) and `format` always falls
back to them for values outside ISO-8859-1. Some callers need the raw header semantics, for
example a proxy that must pass `filename*` through untouched, or a server that must never
emit `name*=` parameters. Add an `extended` option to both, defaulting to `true` (current
behaviour unchanged when it is omitted).

`parse(header, { extended: false })`: a `name*` parameter is not decoded; it is kept verbatim
under its own key, next to any plain parameter of the same name.

```js
parse(`attachment; filename="EURO rates.pdf"; filename*=UTF-8''%E2%82%AC%20rates.pdf`,
      { extended: false });
// { type: "attachment",
//   parameters: { filename: "EURO rates.pdf", "filename*": "UTF-8''%E2%82%AC%20rates.pdf" } }
// today: { type: "attachment", parameters: { filename: "€ rates.pdf" } }
```

`format(obj, { extended: false })`: never generates a `name*=` parameter.

- Values representable in ISO-8859-1 are still written as plain (quoted) parameters, e.g.
  `{ filename: "£ rates.pdf" }` gives `attachment; filename="£ rates.pdf"`.
- A parameter the caller already named with a trailing `*` (e.g. `{ "filename*": "UTF-8''..." }`)
  is written as given.
- A value that would need extended encoding (e.g. `"€ rates.pdf"`) throws a `TypeError` whose
  message starts with `Invalid parameter value`.

Add the option to the `ParseOptions` and `FormatOptions` types in `src/index.ts`, document it
in the README under `parse` and `format`, and add tests to `src/parse.spec.ts` and
`src/format.spec.ts`.
The test suite (`npx vitest run`) must pass.
