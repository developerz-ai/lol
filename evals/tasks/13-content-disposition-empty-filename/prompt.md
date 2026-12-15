# Empty parameter values are not formatted as an empty quoted string

An empty parameter value is valid in a Content-Disposition header: it is the empty
`quoted-string`, `""`. The library mishandles it:

```js
import { create, format } from "content-disposition";

create("");
// throws TypeError: Invalid parameter value:
format({ type: "attachment", parameters: { filename: "" } });
// 'attachment; filename*=UTF-8\'\''   (an empty RFC 8187 extended value)
```

Expected:

```js
create("");                                                   // 'attachment; filename=""'
format({ type: "attachment", parameters: { filename: "" } }); // 'attachment; filename=""'
```

Empty values are plain text, so they belong in a normal quoted parameter, never in the extended
`name*=` form. Non-empty values must format exactly as before.

Fix it in `src/index.ts` and add regression tests to `src/create.spec.ts` and
`src/format.spec.ts`. The test suite (`npx vitest run`) must pass.
