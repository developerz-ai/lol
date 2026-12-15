// Preloaded by `bun test` (bunfig.toml): the scripts' tests talk to fakes, never the network. A
// test that reaches the internet is a flake with an outage attached.
export const SEALED = 'X_NETWORK_SEALED: a scripts test tried to reach the network. Use a fake.';

globalThis.fetch = Object.assign((): Promise<Response> => Promise.reject(new Error(SEALED)), {
  preconnect: () => undefined,
}) as typeof fetch;

// Fixture repos see no developer git config: a global hook, signing or template must never make a
// test commit fail (or pass) on one machine only.
process.env['GIT_CONFIG_GLOBAL'] = '/dev/null';
process.env['GIT_CONFIG_NOSYSTEM'] = '1';
