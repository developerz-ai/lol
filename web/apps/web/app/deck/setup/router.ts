// What tells that a sign-in at a router is through, and where one approves it.
import type { Provider } from '@web/protocol';

export interface Asked {
  /** Exactly what the relay was asked with: its refusal names it so. */
  readonly asked: string;
  /** The providers there were then. */
  readonly before: readonly Provider[];
}

export const originOf = (typed: string): string => {
  const text = typed.trim();
  const full = /^[a-z][a-z0-9+.-]*:\/\//i.test(text) ? text : `https://${text}`;
  return URL.canParse(full) ? new URL(full).origin : text;
};

const same = (one: Provider, other: Provider): boolean =>
  one.name === other.name && one.key === other.key && one.models === other.models;

/**
 * The provider that was not there, or not as it is now, when the sign-in began. By what is in it:
 * a list that is sent again has new objects and nothing new.
 */
export const signedIn = (
  now: readonly Provider[],
  { asked, before }: Asked,
): Provider | undefined =>
  now.find(
    (provider) =>
      originOf(provider.url) === originOf(asked) && !before.some((old) => same(old, provider)),
  );
