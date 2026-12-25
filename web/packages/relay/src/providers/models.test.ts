import { expect, test } from 'bun:test';
import { refuse } from '../problem';
import { caught } from '../testing/caught';
import { asProblem, listModels } from './models';

type Answer = (headers: Headers, url: string) => Response;

const ask = (answer: Answer, key: string | null = 'k-1', url = 'https://a.example.com') => {
  const asked: string[] = [];
  const parts = {
    dial: async (host: string) => {
      if (host === 'inside.example.com') throw refuse('not_reachable', 'no');
      return '203.0.113.7';
    },
    fetch: async (to: string, init: RequestInit) => {
      const headers = new Headers(init.headers);
      asked.push(
        headers.has('x-api-key') || headers.has('anthropic-version') ? 'x-api-key' : 'bearer',
      );
      expect(init.redirect).toBe('manual');
      return answer(headers, to);
    },
  };
  return { asked, list: () => listModels(parts, new URL(url), key) };
};

const status = (code: number) => () => new Response('<b>no</b>', { status: code });

test('a refused key and a silent server are told apart', async () => {
  const refused = ask(status(401));
  expect(await caught(refused.list)).toMatchObject({
    code: 'key_refused',
    fix: 'Copy the key again.',
  });
  expect(refused.asked).toEqual(['bearer', 'x-api-key']);
  expect((await caught(ask(status(403), null).list)).message).toBe('a.example.com needs a key.');
  expect((await caught(ask(status(500)).list)).message).toBe('a.example.com answers 500.');
  expect((await caught(ask(status(302)).list)).code).toBe('unreachable');
  const dead = ask(() => {
    throw new TypeError('ECONNREFUSED k-1');
  });
  const problem = await caught(dead.list);
  expect(problem.code).toBe('unreachable');
  expect(JSON.stringify(problem)).not.toContain('k-1');
  const inside = ask(status(200), 'k', 'https://inside.example.com');
  expect((await caught(inside.list)).code).toBe('not_reachable');
  expect(inside.asked).toEqual([]);
  expect(asProblem(new TypeError('x')).code).toBe('internal');
});

test('a refusal to the second way does not take back the first', async () => {
  const first = ask((headers) => status(headers.has('authorization') ? 401 : 404)());
  expect((await caught(first.list)).code).toBe('key_refused');
});

test('reads the lists of both dialects, cleaned', async () => {
  const openai = ask((headers, url) => {
    expect([headers.get('authorization'), url]).toEqual([
      'Bearer k-1',
      'https://a.example.com/v1/models',
    ]);
    return Response.json({
      data: [{ id: 'm1', name: 'Model\u001b[31m 1' }, { id: 'm2' }, { id: 7 }, null, { id: '' }],
    });
  });
  expect(await openai.list()).toEqual([
    { id: 'm1', name: 'Model [31m 1' },
    { id: 'm2', name: 'm2' },
  ]);
  const anthropic = ask((headers) =>
    headers.get('x-api-key') === 'k-1'
      ? Response.json({ data: [{ id: 'c1', display_name: 'C 1' }] })
      : new Response(null, { status: 401 }),
  );
  expect(await anthropic.list()).toEqual([{ id: 'c1', name: 'C 1' }]);
  const keyless = ask((headers) => {
    expect(headers.has('authorization')).toBe(false);
    return Response.json({ models: [{ id: 'free' }] });
  }, null);
  expect(await keyless.list()).toHaveLength(1);
});

test('no list is an answer; a server of the member is not asked at all', async () => {
  expect(await ask(status(404)).list()).toBeNull();
  expect(await ask(() => new Response('<html>')).list()).toBeNull();
  expect(await ask(() => Response.json({ data: 'x' })).list()).toBeNull();
  const local = ask(status(200), null, 'http://localhost:11434');
  expect(await local.list()).toBeNull();
  expect(local.asked).toEqual([]);
});

test('a list has a size, and what is too long to be a name is left out', async () => {
  const rows = (id: string, count: number) => ({
    data: Array.from({ length: count }, () => ({ id })),
  });
  const large = ask(() => Response.json(rows('m'.repeat(150), 30_000))); // 4.7 MB
  expect((await caught(large.list)).code).toBe('too_large');
  const tiny = ask(() => new Response(`{"data":[${'{},'.repeat(300_000)}{}]}`)); // under 1 MB
  expect((await caught(tiny.list)).code).toBe('too_large');
  expect(await ask(() => Response.json(rows('m', 5_001))).list()).toHaveLength(5_000);
  const long = 'x'.repeat(201);
  const odd = ask(() => Response.json({ data: [{ id: long }, { id: 'm', name: long }] }));
  expect(await odd.list()).toEqual([{ id: 'm', name: 'm' }]);
});

test('a list without an end is cut off', async () => {
  const endless = ask(
    () =>
      new Response(
        new ReadableStream({
          pull: (controller) => controller.enqueue(new Uint8Array(1024 * 1024)),
        }),
      ),
  );
  expect((await caught(endless.list)).code).toBe('too_large');
});

test('OpenRouter lists its models to anybody, so its key is asked for by itself', async () => {
  const url = 'https://openrouter.ai/api/v1';
  const list: Answer = (headers, to) => {
    if (to === `${url}/models`) return Response.json({ data: [{ id: 'm' }] });
    expect(to).toBe(`${url}/key`);
    return new Response(null, {
      status: headers.get('authorization') === 'Bearer good' ? 200 : 401,
    });
  };
  expect((await caught(ask(list, 'wrong', url).list)).message).toContain('does not take this key');
  expect((await caught(ask(list, null, url).list)).message).toBe('openrouter.ai needs a key.');
  expect(await ask(list, 'good', url).list()).toHaveLength(1);
});
