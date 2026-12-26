// A connection to a relay over a socket the test holds the other end of.
import type { Problem, Push, Snapshot } from '@web/protocol';
import { type Access, Connection } from '../app/deck/store/connection';
import { problemOf } from '../app/deck/store/error';
import { aSnapshot, FakeHost, settle } from './relay';

export const setup = (access?: () => Promise<Access>) => {
  const host = new FakeHost();
  const states: string[] = [];
  const why: (Problem | undefined)[] = [];
  const pushes: Push[] = [];
  const snapshots: Snapshot[] = [];
  const terms: [number, string][] = [];
  let tokens = 0;
  const connection = new Connection({
    address: 'https://relay.example.com',
    host,
    access:
      access ??
      (async () => {
        tokens += 1;
        return { token: `t${tokens}`, expiresAt: host.time + 3_600_000, notify: 'n' };
      }),
    words: (code) => ({ code, message: code }),
    admits: ({ id }) => (id === 'relay' ? undefined : { code: 'relay_changed', message: id }),
    on: {
      state: (state, because) => {
        states.push(state);
        why.push(because);
      },
      snapshot: (snapshot) => snapshots.push(snapshot),
      push: (push) => pushes.push(push),
      term: (term, data) => terms.push([term, new TextDecoder().decode(data)]),
    },
  });
  const signIn = async (): Promise<void> => {
    host.socket.onopen?.();
    await settle();
    await host.socket.answer('hello', aSnapshot());
  };
  return { host, connection, states, why, pushes, snapshots, terms, signIn };
};

export const failure = async (promise: Promise<unknown>): Promise<string> =>
  promise.then(
    () => 'it worked',
    (error: unknown) => problemOf(error).code,
  );
