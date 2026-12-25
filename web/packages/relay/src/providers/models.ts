// Whether a provider answers with this key, and what it lists: as `lol init` checks one.
import type { Problem } from '@web/protocol';
import { readBounded } from '../bounded';
import { problemIn, refuse } from '../problem';
import type { Dial } from '../reach';
import { apiUrl, isLocal, isOpenRouter } from './address';

export interface Model {
  readonly id: string;
  readonly name: string;
}

export type Fetch = (url: string, init: RequestInit) => Promise<Response>;

export interface AskParts {
  readonly fetch: Fetch;
  readonly dial: Dial;
}

const WITHIN = 15_000;
/** Counted as it is read, after it was inflated. OpenRouter's list is 1 MB with 50,000 values. */
const LIST_BYTES = 4 * 1024 * 1024;
/** Parsed, a list of `{}` is twenty times its length. */
const LIST_VALUES = 250_000;
const MOST = 5_000;
const LONGEST = 200;

/**
 * A server's own words are shown on a page: one line, no control characters. One that is too long
 * is left out, not cut: the piece would keep all of it in memory.
 */
const clean = (text: unknown): string | null =>
  typeof text === 'string' && text.length <= LONGEST
    ? text.replace(/\p{C}+/gu, ' ').trim() || null
    : null;

/** Before it is parsed; a comma inside a name counts too, and does no harm. */
const checkValues = (body: string): void => {
  let values = 0;
  for (let at = 0; at < body.length; at += 1) {
    const code = body.charCodeAt(at);
    if (code !== 0x2c && code !== 0x5b && code !== 0x7b) continue; // , [ {
    values += 1;
    if (values > LIST_VALUES) throw refuse('too_large', 'The answer is too large.');
  }
};

const readModels = (body: string): readonly Model[] | null => {
  checkValues(body);
  let list: unknown;
  try {
    const value = JSON.parse(body) as { data?: unknown; models?: unknown } | null;
    list = value?.data ?? value?.models;
  } catch {
    return null;
  }
  if (!Array.isArray(list)) return null;
  const models: Model[] = [];
  for (const entry of list.slice(0, MOST) as (Record<string, unknown> | null)[]) {
    const id = clean(entry?.id);
    if (id === null) continue;
    models.push({ id, name: clean(entry?.display_name) ?? clean(entry?.name) ?? id });
  }
  return models;
};

const ask = async (parts: AskParts, url: string, headers: Record<string, string>) => {
  try {
    return await parts.fetch(url, {
      headers: { accept: 'application/json', ...headers },
      signal: AbortSignal.timeout(WITHIN),
      redirect: 'manual', // the key goes to the host that was typed and to no other
    });
  } catch {
    throw refuse(
      'unreachable',
      `${new URL(url).host} does not answer.`,
      'Check the address, or try again in a minute.',
    );
  }
};

const refused = (base: URL, hasKey: boolean) =>
  hasKey
    ? refuse('key_refused', `${base.host} does not take this key.`, 'Copy the key again.')
    : refuse('key_refused', `${base.host} needs a key.`);

/** OpenRouter shows its list to anybody, so that says nothing about the key. */
const checkKey = async (parts: AskParts, base: URL, bearer: Record<string, string>) => {
  const response = await ask(parts, apiUrl(base, '/key'), bearer);
  await response.body?.cancel();
  if (response.status === 401 || response.status === 403) {
    throw refused(base, bearer.authorization !== undefined);
  }
};

/**
 * The models, `null` when the server has no list or is one only the member's servers can reach.
 * Throws when the key is refused or nobody answers.
 */
export const listModels = async (
  parts: AskParts,
  base: URL,
  key: string | null,
): Promise<readonly Model[] | null> => {
  if (isLocal(base)) return null;
  await parts.dial(base.hostname);
  const url = apiUrl(base, '/models');
  const bearer: Record<string, string> = key === null ? {} : { authorization: `Bearer ${key}` };
  if (isOpenRouter(base)) await checkKey(parts, base, bearer);
  let response = await ask(parts, url, bearer);
  // Anthropic refuses a bearer key, so a refusal is asked again its way.
  if ([400, 401, 403].includes(response.status)) {
    const other = await ask(parts, url, {
      'anthropic-version': '2023-06-01',
      ...(key === null ? {} : { 'x-api-key': key }),
    });
    const [kept, left] = [404, 405].includes(other.status) ? [response, other] : [other, response];
    await left.body?.cancel();
    response = kept;
  }
  if (response.ok) return readModels(await readBounded(response, LIST_BYTES));
  await response.body?.cancel();
  if (response.status === 404 || response.status === 405) return null;
  if (response.status === 401 || response.status === 403) throw refused(base, key !== null);
  throw refuse(
    'unreachable',
    `${base.host} answers ${response.status}.`,
    'Check the address, or try again in a minute.',
  );
};

export const asProblem = (thrown: unknown): Problem =>
  problemIn(thrown) ?? { code: 'internal', message: 'The provider could not be checked.' };
