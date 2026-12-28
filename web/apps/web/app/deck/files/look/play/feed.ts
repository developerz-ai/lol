// What a player asks for, from the file on the server. Each answer is one part: the player asks for
// the next when it needs it, and for none after somebody has stopped it.
import { clientTransport } from '@ultimat3/core/page';
import type { Source } from '../source';
import { type Asked, PLAY, type Told } from './address';

const PART = 512 * 1024;

/** `bytes=100-`, `bytes=100-200`; the end of the file, `bytes=-500`, is asked for by some. */
export const rangeOf = (header: string | null, size: number): readonly [number, number] => {
  const [, from = '', to = ''] = /^bytes=(\d*)-(\d*)$/.exec(header ?? '') ?? [];
  if (from === '' && to !== '') return [Math.max(0, size - Number(to)), size];
  const at = Number(from);
  return [at, Math.min(size, to === '' ? size : Number(to) + 1)];
};

export const answerOf = async (source: Source, type: string, asked: Asked): Promise<Told> => {
  const size = await source.size();
  const [from, to] = rangeOf(asked.range, size);
  if (from >= to) {
    return { status: 416, headers: { 'content-range': `bytes */${size}` }, body: null };
  }
  const bytes = await source.read(from, Math.min(PART, to - from));
  return {
    status: 206,
    headers: {
      'content-type': type,
      'content-length': String(bytes.length),
      'content-range': `bytes ${from}-${from + bytes.length - 1}/${size}`,
      'accept-ranges': 'bytes',
      'cache-control': 'no-store',
      'x-content-type-options': 'nosniff',
    },
    body: bytes.buffer,
  };
};

type Hears = Pick<
  ServiceWorkerContainer,
  'controller' | 'addEventListener' | 'removeEventListener'
>;

/** Whether the worker of this page hands on what a player asks for. */
export const canStream = async (worker: Hears | undefined): Promise<boolean> => {
  if (!worker?.controller) return false;
  // One of an older release asks the server, which knows no such page.
  const ping = { method: 'GET', url: `${PLAY}ping`, responseType: 'text' } as const;
  return clientTransport(ping).then(
    (answer) => answer === '',
    () => false,
  );
};

export interface Feed {
  readonly address: string;
  stop(): void;
}

/** An address for a player, for as long as it is shown. */
export const feed = (
  worker: Hears,
  source: Source,
  type: string,
  fail: (error: unknown) => void,
): Feed => {
  const id = crypto.randomUUID();
  const hear = ({ data, ports }: MessageEvent<Asked>): void => {
    if (data?.play !== id) return;
    answerOf(source, type, data).then(
      (told) => ports[0]?.postMessage(told, told.body === null ? [] : [told.body]),
      (error: unknown) => {
        ports[0]?.postMessage({ status: 503, headers: {}, body: null } satisfies Told);
        fail(error);
      },
    );
  };
  worker.addEventListener('message', hear);
  return {
    address: PLAY + id,
    stop: () => worker.removeEventListener('message', hear),
  };
};
