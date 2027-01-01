import { expect, test } from 'bun:test';
import { allowHost } from '@ultimat3/testing';
import { MAX_UPLOAD_BYTES, UPLOAD_PART_BYTES } from '@web/protocol';
import { refuse } from './problem';
import { caught } from './testing/caught';
import { HUB } from './testing/hub';
import { makeWorld } from './testing/world';
import { PARTS_EACH, type Part, UPLOAD_IDLE, UPLOADS_EACH, Uploads } from './uploads';

const text = (value: string) => new TextEncoder().encode(value);

const make = () => {
  const clock = { now: 0 };
  const uploads = new Uploads(() => clock.now);
  const got: string[] = [];
  const write = async (body: ReadableStream<Uint8Array>) => {
    got.push(await new Response(body).text());
    return { path: 'up/a.txt' };
  };
  const part = (bytes: string, at: number, id: string | null = null, more = {}): Part => ({
    member: 'gh:1',
    session: 'b.1',
    size: 6,
    at,
    id,
    bytes: text(bytes),
    ...more,
  });
  return { clock, uploads, got, write, part };
};

test('parts that do not fit together are refused', async () => {
  const { uploads, write, part } = make();
  const code = async (one: Part) => (await caught(() => uploads.take(one, write))).code;
  expect(await code(part('ab', 2))).toBe('invalid');
  expect(await code(part('ab', 0, null, { size: MAX_UPLOAD_BYTES + 1 }))).toBe('too_large');
  expect(await code(part('ab', 0, 'made-up'))).toBe('not_found');
  const { id } = await uploads.take(part('ab', 0), write);
  expect(await code(part('ef', 4, id))).toBe('invalid');
  expect(await code(part('cdefg', 2, id))).toBe('invalid');
  expect(await code(part('cd', 2, id, { member: 'gh:2' }))).toBe('not_found');
  expect(await code(part('cd', 2, id, { session: 'b.2' }))).toBe('not_found');
});

test('a file arrives whole, also when a part or the last answer comes twice', async () => {
  const { uploads, got, write, part } = make();
  const { id } = await uploads.take(part('ab', 0), write);
  expect(await uploads.take(part('cd', 2, id), write)).toEqual({ id, at: 4, path: null });
  expect(await uploads.take(part('cd', 2, id), write)).toEqual({ id, at: 4, path: null });
  const last = { id, at: 6, path: 'up/a.txt' };
  expect(await uploads.take(part('ef', 4, id), write)).toEqual(last);
  expect(await uploads.take(part('ef', 4, id), write)).toEqual(last);
  expect(got).toEqual(['abcdef']);
  const empty = await uploads.take(part('', 0, null, { size: 0 }), write);
  expect(empty.path).toBe('up/a.txt');
});

test('one part at a time', async () => {
  const { uploads, part } = make();
  const { promise, resolve } = Promise.withResolvers<void>();
  const slow = async (body: ReadableStream<Uint8Array>) => {
    const reader = body.getReader();
    await reader.read();
    await promise;
    while (!(await reader.read()).done);
    return { path: 'p' };
  };
  const { id } = await uploads.take(part('ab', 0), slow);
  const second = uploads.take(part('cd', 2, id), slow);
  expect((await caught(() => uploads.take(part('ef', 4, id), slow))).code).toBe('invalid');
  resolve();
  expect((await second).at).toBe(4);
});

test('what the box says of a file that failed is what the page hears', async () => {
  const { uploads, part } = make();
  const full = async (body: ReadableStream<Uint8Array>) => {
    await body.getReader().read();
    throw refuse('no_space', 'The disk is full.');
  };
  const send = async () => {
    const { id } = await uploads.take(part('ab', 0), full);
    await uploads.take(part('cd', 2, id), full);
  };
  expect((await caught(send)).code).toBe('no_space');
});

test('an upload that stops goes by itself, with its session, or with its member', async () => {
  const { clock, uploads, part } = make();
  const ends: string[] = [];
  const watch = (name: string) => async (body: ReadableStream<Uint8Array>) => {
    await new Response(body).text().catch(() => ends.push(name));
    return { path: 'p' };
  };
  await uploads.take(part('ab', 0), watch('idle'));
  clock.now += UPLOAD_IDLE + 1;
  await uploads.take(part('ab', 0, null, { session: 'b.2' }), watch('session'));
  await uploads.take(part('ab', 0, null, { session: 'b.3' }), watch('member'));
  uploads.sweep();
  await Bun.sleep(1);
  expect(ends).toEqual(['idle']);
  uploads.endSession('b.2');
  uploads.endMember('gh:1');
  await Bun.sleep(1);
  expect(ends).toEqual(['idle', 'session', 'member']);
});

test('a member sends a few files at once and no more', async () => {
  const { uploads, write, part } = make();
  for (let n = 0; n < UPLOADS_EACH; n += 1) await uploads.take(part('ab', 0), write);
  expect((await caught(() => uploads.take(part('ab', 0), write))).code).toBe('too_many');
  await uploads.take(part('ab', 0, null, { member: 'gh:2' }), write);
});

test('a part is measured by what came, not by what was said', async () => {
  const post = (size: number) =>
    new Request('https://a.example.com', { method: 'POST', body: new Uint8Array(size) });
  const { uploads } = make();
  const read = (size: number) => uploads.read('gh:1', post(size));
  expect((await read(UPLOAD_PART_BYTES)).length).toBe(UPLOAD_PART_BYTES);
  for (let n = 0; n < 2 * PARTS_EACH; n += 1) {
    expect((await caught(() => read(UPLOAD_PART_BYTES + 1))).code).toBe('too_large');
  }
});

test('parts a member sends at once are read a few at a time, as each is a megabyte here', async () => {
  const { uploads } = make();
  const { promise, resolve } = Promise.withResolvers<void>();
  const slow = () =>
    new Request('https://a.example.com', {
      method: 'POST',
      body: new ReadableStream<Uint8Array>({
        async pull(to) {
          await promise;
          to.enqueue(text('ab'));
          to.close();
        },
      }),
    });
  const reads = Array.from({ length: PARTS_EACH }, () => uploads.read('gh:1', slow()));
  expect((await caught(() => uploads.read('gh:1', slow()))).code).toBe('too_many');
  const other = uploads.read('gh:2', slow());
  resolve();
  for (const read of [...reads, other]) expect((await read).length).toBe(2);
  expect((await uploads.read('gh:1', slow())).length).toBe(2);
});

test('an upload needs the page of the hub, a good token, and a name', async () => {
  await using world = await makeWorld();
  allowHost(world.url);
  await world.page(1);
  const send = async (query: string, headers: Record<string, string>, method = 'POST') =>
    fetch(`http://${world.url}/upload?${query}`, { method, headers });
  const whole = 'session=x.1&name=a&size=1&at=0';
  const bearer = { origin: HUB, authorization: `Bearer ${await world.token(1)}` };
  expect((await send(whole, {})).status).toBe(403);
  expect((await send(whole, { ...bearer, origin: 'https://evil.example.com' })).status).toBe(403);
  expect((await send(whole, { origin: HUB })).status).toBe(401);
  expect((await send(whole, { origin: HUB, authorization: 'Bearer x' })).status).toBe(401);
  expect((await send('session=x.1&size=1&at=0', bearer)).status).toBe(400);
  expect((await send('session=x.1&name=a&at=0', bearer)).status).toBe(400);
  expect((await send(whole, bearer, 'PUT')).status).toBe(405);
  const preflight = await send(whole, { origin: HUB }, 'OPTIONS');
  expect(preflight.status).toBe(204);
  expect(preflight.headers.get('access-control-allow-origin')).toBe(HUB);
  expect(preflight.headers.get('access-control-allow-headers')).toContain('authorization');
});
