import { expect, test } from 'bun:test';
import { MAX_UPLOAD_BYTES, UPLOAD_PART_BYTES } from '@web/protocol';
import { FakeHost } from '../../../test/relay';
import { problemOf, relayError } from './error';
import { upload } from './upload';

const setup = (size: number) => {
  const host = new FakeHost();
  const sent: number[] = [];
  const abort = new AbortController();
  const run = () =>
    upload({
      address: 'https://relay.example.com',
      to: { session: 's1', name: 'a b.png' },
      file: new File([new Uint8Array(size)], 'a b.png'),
      token: async () => 'secret',
      host: {
        post: (url, init) => host.post(url, init),
        // Pauses take no time here.
        later: (done) => {
          done();
          return () => undefined;
        },
      },
      words: (code) => ({ code, message: code }),
      onProgress: (at) => sent.push(at),
      signal: abort.signal,
    });
  return { host, sent, run, abort };
};

const why = async (promise: Promise<unknown>): Promise<string> =>
  promise.then(
    () => 'it worked',
    (error: unknown) => problemOf(error).code,
  );

test('a file that is too large is not sent at all', async () => {
  const { host, run } = setup(MAX_UPLOAD_BYTES + 1);
  expect(await why(run())).toBe('too_large');
  expect(host.posted).toEqual([]);
});

test('the relay’s own refusal ends it at once', async () => {
  const { host, run } = setup(10);
  host.onPost = () => {
    throw relayError({ code: 'not_found', message: 'The session is gone.' });
  };
  expect(await why(run())).toBe('not_found');
  expect(host.posted).toHaveLength(1);
});

test('a network that stays away ends it after a few tries', async () => {
  const { host, run } = setup(10);
  host.onPost = () => {
    throw new RangeError('offline');
  };
  expect(await why(run())).toBe('unreachable');
  expect(host.posted).toHaveLength(4);
});

test('given up, it says so and not that something failed', async () => {
  const { host, run, abort } = setup(10);
  host.onPost = () => {
    abort.abort();
    throw new RangeError('aborted');
  };
  expect(await why(run())).toBe('cancelled');
});

test('parts go in their order, one that got lost again, and the path comes with the last', async () => {
  const { host, sent, run } = setup(2 * UPLOAD_PART_BYTES + 5);
  let lost = false;
  host.onPost = (url) => {
    const at = Number(url.searchParams.get('at'));
    if (at === UPLOAD_PART_BYTES && !lost) {
      lost = true;
      throw new RangeError('cut');
    }
    const next = Math.min(at + UPLOAD_PART_BYTES, 2 * UPLOAD_PART_BYTES + 5);
    return { id: 'u7', at: next, path: next > 2 * UPLOAD_PART_BYTES ? 'tmp/lol/a b.png' : null };
  };
  expect(await run()).toBe('tmp/lol/a b.png');
  expect(host.posted.map((each) => [each.url.searchParams.get('at'), each.size])).toEqual([
    ['0', UPLOAD_PART_BYTES],
    [String(UPLOAD_PART_BYTES), UPLOAD_PART_BYTES],
    [String(UPLOAD_PART_BYTES), UPLOAD_PART_BYTES],
    [String(2 * UPLOAD_PART_BYTES), 5],
  ]);
  const first = host.posted[0]?.url;
  expect(first?.href).toStartWith('https://relay.example.com/upload?');
  expect(first?.searchParams.get('name')).toBe('a b.png');
  expect(first?.searchParams.get('id')).toBeNull();
  expect(host.posted[1]?.url.searchParams.get('id')).toBe('u7');
  expect(host.posted[0]?.token).toBe('secret');
  expect(sent).toEqual([UPLOAD_PART_BYTES, 2 * UPLOAD_PART_BYTES, 2 * UPLOAD_PART_BYTES + 5]);
});

test('a relay that takes the parts and never gets further is not sent to for ever', async () => {
  for (const said of [{ id: 'u', at: 0, path: null }, { id: 'u', at: 'far', path: null }, 'yes']) {
    const { host, run } = setup(10);
    host.onPost = () => said;
    expect(await why(run())).toBe('bad_answer');
    expect(host.posted).toHaveLength(1);
  }
});
