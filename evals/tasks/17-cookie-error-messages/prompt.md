# Clean up conventions in `src/index.ts`: consistent error messages, `??` defaults

The validation errors thrown by `stringifyCookie` and `stringifySetCookie` use four different
prefixes for the same kind of problem (`argument name is invalid`, `argument val is invalid`,
`cookie val is invalid`, `option maxAge is invalid`, `option domain is invalid`, ...). Callers
matching on them have to know which is which. Make them consistent, and tidy two related
conventions while there:

1. Every `TypeError` thrown by `stringifyCookie` and `stringifySetCookie` reads
   `cookie <field> is invalid: <value>`, where `<field>` is the cookie property at fault:
   `name`, `value`, `maxAge`, `domain`, `path`, `expires`, `priority` or `sameSite`
   (e.g. `cookie value is invalid: ;`, `cookie sameSite is invalid: foo`).
2. Option defaults use nullish coalescing (`options?.encode ?? defaultEncode`), not `||`, in
   all four public functions.
3. The internal URL-decoding helper is named `defaultDecode`, matching `defaultEncode`.

This is a refactor: apart from the message text, behaviour must not change. Update the
expectations in `src/stringify-cookie.spec.ts` and `src/stringify-set-cookie.spec.ts`; the
whole test suite (`npx vitest run`) must pass.
