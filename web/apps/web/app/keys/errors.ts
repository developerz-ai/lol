import { defineError } from '@ultimat3/core/page';

const MAKE = 'openssl genpkey -algorithm ed25519 -outform DER | base64 -w0';

/** The value is never in the message: it is the key. */
export const SigningKeyError = defineError<{ readonly name: string; readonly why: string }>({
  code: 'X_LOL_SIGNING_KEY',
  title: 'the key that signs relay tokens cannot be used',
  status: 500,
  cause: ({ name, why }) => `${name} ${why}`,
  fix: ({ name }) => `export ${name}="$(${MAKE})"`,
});
