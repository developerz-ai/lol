// One script on a channel of its own, from its first byte to its exit code.
import type { ClientChannel } from 'ssh2';
import { refuse } from '../../problem';
import { afterMark } from './command';
import { LATE, OFFLINE } from './trunk';

/** What a script may answer, where the caller does not say more. */
const MAX_OUTPUT = 256 * 1024;
/** What of a script's complaints is worth more than its cost. */
const MAX_WORDS = 4000;
export const RUN_TIMEOUT_MS = 30_000;

export interface Ran {
  readonly code: number;
  readonly out: string;
  readonly err: string;
}

export interface RunOptions {
  readonly args?: readonly string[];
  readonly input?: string | Uint8Array | ReadableStream<Uint8Array>;
  readonly timeoutMs?: number;
  /** Bytes it may answer. */
  readonly max?: number;
}

const feed = async (channel: ClientChannel, input: RunOptions['input']): Promise<void> => {
  if (input instanceof ReadableStream) {
    for await (const chunk of input) {
      if (channel.write(chunk)) continue;
      await new Promise<void>((resolve) => {
        const go = (): void => {
          channel.off('drain', go);
          channel.off('close', go);
          resolve();
        };
        channel.on('drain', go);
        channel.on('close', go);
      });
    }
  } else if (input !== undefined) {
    channel.write(input);
  }
  channel.end();
};

/** `running` has, for as long as it runs, what ends it as if the connection were lost. */
export const runOn = (
  channel: ClientChannel,
  bytes: string,
  options: RunOptions,
  running: Set<() => void>,
): Promise<Ran> =>
  new Promise((resolve, reject) => {
    const out: Buffer[] = [];
    const err: Buffer[] = [];
    let size = 0;
    let code: number | null = null;
    const stop = (error: Error): void => {
      clearTimeout(timer);
      channel.close();
      reject(error);
    };
    const timer = setTimeout(() => stop(LATE()), options.timeoutMs ?? RUN_TIMEOUT_MS);
    const cut = (): void => stop(OFFLINE());
    running.add(cut);
    const keep = (into: Buffer[]) => (bytes: Buffer) => {
      size += bytes.length;
      if (size > (options.max ?? MAX_OUTPUT))
        return stop(refuse('too_much', 'The server answered too much.'));
      into.push(bytes);
    };
    channel.on('data', afterMark(keep(out)));
    channel.stderr.on('data', keep(err));
    channel.on('exit', (status: number | null) => {
      code = status ?? 255;
    });
    channel.on('error', () => undefined);
    channel.on('close', () => {
      clearTimeout(timer);
      running.delete(cut);
      if (code === null) return reject(OFFLINE());
      resolve({
        code,
        out: Buffer.concat(out).toString('utf8'),
        // The end says why. It is shown to a person, and kept with a step of the setup.
        err: Buffer.concat(err).toString('utf8').trim().slice(-MAX_WORDS),
      });
    });
    channel.write(bytes);
    void feed(channel, options.input).catch((error: unknown) =>
      stop(error instanceof Error ? error : OFFLINE()),
    );
  });
