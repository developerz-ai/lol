# Expand test coverage of `stringifyCookie`

`stringifyCookie` (in `src/index.ts`) serializes an object of cookie names and values into a
`Cookie` request header. Its spec, `src/stringify-cookie.spec.ts`, only checks a handful of
happy paths. Extend that spec so it pins the behaviour down:

- An empty object, and an object whose values are all `undefined`, give `""`.
- Empty-string values are kept: `{ a: "" }` gives `"a="` and `{ a: "", b: "" }` gives
  `"a=; b="`.
- Values are URL-encoded by default: `"bar baz"` becomes `bar%20baz`, `"a=b"` becomes
  `a%3Db`, `"hello;world"` becomes `hello%3Bworld`.
- A custom `encode` option is used instead of the default (e.g. a base64 encoder), and a
  custom encoder that produces an invalid cookie value throws.
- Names containing a space, `;`, a tab or a newline throw `cookie name is invalid`; valid
  token characters such as `!`, `#`, `$`, `&`, `*`, `+`, `-`, `.`, `^`, `_`, `` ` ``, `|`, `~`
  and digits are accepted.
- Round trips: `parseCookie(stringifyCookie(obj))` gives back `obj`, including values that
  need encoding, empty values, and a matching custom `encode`/`decode` pair.

Only add tests: do not change `src/index.ts`. The spec must pass with
`npx vitest run src/stringify-cookie.spec.ts`.
