// A relay's address as everybody writes it and as it is kept: an origin, `https://relay.example.com`.
// The page uses it to say at once what is wrong, the server to be sure.

const LOCAL = new Set(['localhost', '127.0.0.1', '[::1]']);

/**
 * The origin of what somebody typed, or `null` when it cannot be a relay. `https://` may be left
 * out. Plain `http` is for a relay on this machine, and only where `localHttp` allows it: a page
 * served over https reaches no other.
 */
export function relayAddress(typed: string, localHttp: boolean): string | null {
  const text = typed.trim();
  const full = /^[a-z][a-z0-9+.-]*:\/\//i.test(text) ? text : `https://${text}`;
  if (text === '' || !URL.canParse(full)) return null;
  const url = new URL(full);
  if (url.username !== '' || url.password !== '') return null;
  if (url.pathname !== '/' || url.search !== '' || url.hash !== '') return null;
  if (url.protocol === 'https:') return url.origin;
  return url.protocol === 'http:' && localHttp && LOCAL.has(url.hostname) ? url.origin : null;
}

/** What a relay is called until its owner says otherwise. */
export const relayName = (address: string): string => new URL(address).host;
