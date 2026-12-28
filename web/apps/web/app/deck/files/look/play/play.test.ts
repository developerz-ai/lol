import { expect, test } from '@ultimat3/testing';
import { wav } from '../../../../../../../packages/relay/dev/samples/make';
import { toldIn } from '../errors';
import { aSource, aStage } from '../testing/file';
import { aPage, El } from '../testing/page';
import { type Asked, PLAY, type Told } from './address';
import { answerOf, canStream, feed, rangeOf } from './feed';
import { film, sound } from './play';
import { answerPlays, withPlays } from './worker';

test('a range is what a player asks for, cut to the file', () => {
  const all: readonly (readonly [string | null, number, number])[] = [
    [null, 0, 100],
    ['bytes=0-', 0, 100],
    ['bytes=40-', 40, 100],
    ['bytes=40-49', 40, 50],
    ['bytes=40-900', 40, 100],
    ['bytes=-30', 70, 100],
    ['bytes=-300', 0, 100],
    ['lines=1-2', 0, 100],
  ];
  for (const [header, from, to] of all)
    expect([header, ...rangeOf(header, 100)]).toEqual([header, from, to]);
});

test('an answer is one part of the file, and nothing past its end', async () => {
  const file = new Uint8Array(1_500_000).fill(7);
  const { source } = aSource('/a.mp4', { '/a.mp4': file });
  const ask = (range: string | null) => answerOf(source, 'video/mp4', { play: 'x', range });
  const first = await ask(null);
  expect([first.status, first.body?.byteLength]).toEqual([206, 512 * 1024]);
  expect(first.headers).toMatchObject({
    'content-range': 'bytes 0-524287/1500000',
    'content-type': 'video/mp4',
    'x-content-type-options': 'nosniff',
  });
  const last = await ask('bytes=1499990-');
  expect([last.headers['content-range'], last.body?.byteLength]).toEqual([
    'bytes 1499990-1499999/1500000',
    10,
  ]);
  const past = await ask('bytes=1500000-');
  expect([past.status, past.headers['content-range'], past.body]).toEqual([
    416,
    'bytes */1500000',
    null,
  ]);
});

/** The service worker with the page it belongs to, in one thread. */
const aWorker = (start: typeof answerPlays = answerPlays, longest?: number) => {
  const page = new EventTarget();
  let hear: ((event: never) => void) | undefined;
  let isThere = true;
  start(
    {
      addEventListener: (_: string, listener: typeof hear) => {
        hear = listener;
      },
      clients: {
        get: async (id: string) =>
          id === 'me' && isThere
            ? {
                postMessage: (data: Asked, ports: MessagePort[]) =>
                  page.dispatchEvent(new MessageEvent('message', { data, ports })),
              }
            : undefined,
      },
    } as never,
    PLAY,
    longest,
  );
  /** What the worker answers, or `undefined` for what it leaves to the next listener. */
  const get = async (url: string, fields: Readonly<Record<string, unknown>> = {}) => {
    const { destination = 'video', clientId = 'me', range = null } = fields;
    let answer: Promise<Response> | undefined;
    let isStopped = false;
    hear?.({
      request: { url, destination, headers: { get: () => range } },
      clientId,
      respondWith: (given: Promise<Response>) => {
        answer = given;
      },
      stopImmediatePropagation: () => {
        isStopped = true;
      },
    } as never);
    expect(isStopped).toBe(answer !== undefined);
    return answer;
  };
  return {
    page: Object.assign(page, { controller: {} }) as never,
    get,
    leave: () => {
      isThere = false;
    },
  };
};

const HERE = 'https://lol.example.com';

test('the worker hands on what a player asks the page for, and nobody else', async () => {
  using _ = aPage({ location: { origin: HERE } });
  const worker = aWorker();
  const failures: unknown[] = [];
  const { source } = aSource('/a.wav', { '/a.wav': wav() });
  const { address, stop } = feed(worker.page, source, 'audio/wav', (error) => failures.push(error));
  const answer = await worker.get(HERE + address, { destination: 'audio', range: 'bytes=0-43' });
  expect([answer?.status, answer?.headers.get('content-type')]).toEqual([206, 'audio/wav']);
  expect((await answer?.bytes())?.slice(0, 4)).toEqual(new TextEncoder().encode('RIFF'));
  // Opened as a page, a script or by another one it is nothing.
  const status = async (fields: Parameters<typeof worker.get>[1], url = HERE + address) =>
    (await worker.get(url, fields))?.status;
  expect(await status({ destination: 'document' })).toBe(404);
  expect(await status({ clientId: 'other' })).toBe(404);
  expect(await status({}, `${HERE}${PLAY}ping`)).toBe(204);
  expect(await status({}, `${HERE}/deck`)).toBeUndefined();
  expect(await status({}, `https://example.com${address}`)).toBeUndefined();
  expect(failures).toEqual([]);
  stop();
  worker.leave();
  expect(await status({})).toBe(404);
});

test('a part that cannot be read is told to the window and to the player', async () => {
  using _ = aPage({ location: { origin: HERE } });
  const worker = aWorker();
  const failures: unknown[] = [];
  const { source } = aSource('/a.wav', {});
  const { address } = feed(worker.page, source, 'audio/wav', (error) => failures.push(error));
  expect((await worker.get(HERE + address))?.status).toBe(503);
  expect(failures.map((error) => toldIn(error).problem?.code)).toEqual(['not_found']);
});

test('a window that closed meanwhile leaves no player waiting', async () => {
  using _ = aPage({ location: { origin: HERE } });
  const worker = aWorker(answerPlays, 5);
  const { source } = aSource('/a.wav', { '/a.wav': wav() });
  const { address, stop } = feed(worker.page, source, 'audio/wav', () => undefined);
  stop();
  const answer = await Promise.race([worker.get(HERE + address), Bun.sleep(500)]);
  expect(answer?.status).toBe(504);
});

test('it stands in front of the worker of the framework, as text', async () => {
  const text = withPlays('self.rest = 1;');
  expect(text).toEndWith('\nself.rest = 1;');
  // It runs there with nothing of this file around it.
  using _ = aPage({ location: { origin: HERE } });
  const worker = aWorker((scope) => new Function('self', text)(scope));
  expect((await worker.get(`${HERE}${PLAY}ping`))?.status).toBe(204);
  expect((await worker.get(`${HERE}${PLAY}x`, { clientId: 'gone' }))?.status).toBe(404);
});

test('there is a worker only when one answers', async () => {
  const answers = (answer: () => Promise<Response>) => aPage({ fetch: answer });
  {
    using _ = answers(async () => new Response(null, { status: 204 }));
    expect(await canStream(undefined)).toBe(false);
    expect(await canStream({ controller: null } as never)).toBe(false);
    expect(await canStream({ controller: {} } as never)).toBe(true);
  }
  {
    // One of an older release asks the server, which knows no such page.
    using _ = answers(async () => new Response('', { status: 404 }));
    expect(await canStream({ controller: {} } as never)).toBe(false);
  }
  {
    using _ = answers(() => Promise.reject(new RangeError('offline')));
    expect(await canStream({ controller: {} } as never)).toBe(false);
  }
});

class FakeVideo extends El {
  static [Symbol.hasInstance](el: El): boolean {
    return el.tagName === 'video';
  }
}

const playerIn = (page: ReturnType<typeof aPage>, ends: 'known' | 'refused'): { log: string[] } => {
  const log: string[] = [];
  page.onMade = (el) => {
    if (el.tagName !== 'video' && el.tagName !== 'audio') return;
    Object.assign(el, {
      ...{
        paused: true,
        currentTime: 0,
        volume: 1,
        duration: 63,
        videoWidth: 640,
        videoHeight: 360,
      },
      load: () => log.push('load'),
      pause: () => {
        el.paused = true;
        log.push('pause');
      },
      play: async () => {
        el.paused = false;
        log.push('play');
      },
    });
    queueMicrotask(async () => {
      await Bun.sleep(1);
      const heard = (ends === 'known' ? el.onloadedmetadata : el.onerror) as
        | (() => void)
        | undefined;
      heard?.();
    });
  };
  return { log };
};

test('without a worker it is loaded whole; its keys play, go on and make it louder', async () => {
  using page = aPage({ navigator: {}, HTMLVideoElement: FakeVideo });
  const { log } = playerIn(page, 'known');
  const { stage, hooks, el, told } = aStage('/a.mp4', { '/a.mp4': 'film' });
  const shown = await film(stage, hooks);
  const [player] = el.all('video');
  if (player === undefined) expect.unreachable('no player');
  expect([told.facts, player.attributes['aria-label'], player.controls]).toEqual([
    '640 × 360 · 1m',
    'a.mp4',
    true,
  ]);
  expect(page.urls.get(String(player.src))?.type).toBe('video/mp4');
  shown.move?.(-1, 0);
  expect(player.currentTime).toBe(0);
  shown.move?.(1, 0);
  shown.move?.(1, 0);
  expect(player.currentTime).toBe(10);
  shown.move?.(0, 1);
  expect(player.volume).toBeCloseTo(0.9);
  shown.press?.();
  shown.press?.();
  expect(log).toEqual(['play', 'pause']);
  (player.onerror as () => void)();
  expect(told.failures.map((error) => toldIn(error).reason)).toEqual(['notPlayed']);
  shown.dispose();
  expect([log.at(-1), player.src, page.urls.size]).toEqual(['load', '', 0]);
});

test('with a worker nothing is loaded before it is asked for', async () => {
  const worker = Object.assign(new EventTarget(), { controller: {} });
  using page = aPage({
    navigator: { serviceWorker: worker },
    HTMLVideoElement: FakeVideo,
    fetch: async () => new Response(null, { status: 204 }),
  });
  playerIn(page, 'known');
  const { stage, hooks, el, asked, told } = aStage('/a.wav', { '/a.wav': wav() });
  const shown = await sound(stage, hooks);
  const [player] = el.all('audio');
  expect(String(player?.src)).toStartWith(PLAY);
  expect([told.facts, asked.length, page.urls.size]).toEqual(['1m', 0, 0]);
  const play = String(player?.src).slice(PLAY.length);
  const { port1, port2 } = new MessageChannel();
  const answer = new Promise<Told>((done) => {
    port1.onmessage = ({ data }) => done(data);
  });
  worker.dispatchEvent(
    new MessageEvent('message', { data: { play, range: null }, ports: [port2] }),
  );
  expect((await answer).status).toBe(206);
  port1.close();
  shown.dispose();
});

test('closed while it asks for the worker, it makes no player and hears nothing', async () => {
  const worker = Object.assign(new EventTarget(), { controller: {} });
  let heard = 0;
  worker.addEventListener = () => {
    heard += 1;
  };
  const { stage, hooks, el, close } = aStage('/a.wav', { '/a.wav': wav() });
  using page = aPage({
    navigator: { serviceWorker: worker },
    HTMLVideoElement: FakeVideo,
    fetch: async () => {
      close();
      return new Response(null, { status: 204 });
    },
  });
  const ended = sound(stage, hooks).catch((error: Error) => error.name);
  expect(await Promise.race([ended, Bun.sleep(500)])).toBe('AbortError');
  expect([heard, el.children.length, page.urls.size]).toEqual([0, 0, 0]);
});

test('one the browser cannot play says so, and holds nothing', async () => {
  using page = aPage({ navigator: {}, HTMLVideoElement: FakeVideo });
  playerIn(page, 'refused');
  const { stage, hooks } = aStage('/a.mov', { '/a.mov': 'film' });
  const thrown = await film(stage, hooks).catch((error: unknown) => error);
  expect([toldIn(thrown).reason, page.urls.size]).toEqual(['notPlayed', 0]);
});
