// A line to a test server, with what it told so far.
import type { Problem } from '@web/protocol';
import { makeGate } from '../ssh/gate';
import { Line, type LineOptions } from '../ssh/line';
import { makeTestKey, type Sshd } from './sshd';

export interface TestLine extends Disposable {
  readonly line: Line;
  readonly told: string[];
  readonly problems: Problem[];
  pinned: string | null;
  /** The next thing it tells: `up key`, `down refused_key refused`. */
  next(): Promise<string>;
}

export const testLine = (
  sshd: Sshd,
  options: LineOptions & {
    readonly key?: { privateKey: string; publicKey: string };
    readonly before?: string;
    /** Nobody has said yes to its host key yet. */
    readonly isNew?: boolean;
  } = {},
): TestLine => {
  const key = options.key ?? makeTestKey();
  if (options.key === undefined) sshd.accept.add(key.publicKey);
  const waiting: ((text: string) => void)[] = [];
  let read = 0;
  const tell = (text: string): void => {
    test.told.push(text);
    waiting.shift()?.(text);
  };
  const line = new Line(
    {
      address: () => Promise.resolve('127.0.0.1'),
      port: sshd.port,
      user: 'dev',
      key: () => key,
      before: () => options.before ?? null,
      pinned: () => test.pinned,
      pin: (hostKey) => {
        test.pinned = hostKey;
      },
    },
    {
      up: (by) => tell(`up ${by}`),
      down: (why, refused) => {
        test.problems.push(why);
        tell(`down ${why.code}${refused ? ' refused' : ''}`);
      },
    },
    { gate: makeGate(), pauses: [0], ...options },
  );
  const test: TestLine = {
    line,
    told: [],
    problems: [],
    pinned: options.isNew ? null : sshd.hostKey,
    next: () => {
      const text = test.told[read];
      if (text !== undefined) {
        read += 1;
        return Promise.resolve(text);
      }
      read += 1;
      return new Promise((resolve) => waiting.push(resolve));
    },
    [Symbol.dispose]: () => line.close(),
  };
  return test;
};
