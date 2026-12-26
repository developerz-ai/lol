import { describe, expect, test } from 'bun:test';
import { type Problem, type Push, readTermFrame, type Snapshot, termFrame } from '@web/protocol';
import { aSnapshot, FakeHost, settle } from '../../../test/relay';
import { type Access, Connection } from './connection';
import { problemOf } from './error';

const setup = (access?: () => Promise<Access>) => {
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

const failure = async (promise: Promise<unknown>): Promise<string> =>
  promise.then(
    () => 'it worked',
    (error: unknown) => problemOf(error).code,
  );

describe('what does not fit', () => {
  test('a frame that is none, or of a kind nobody knows, is passed over', async () => {
    const { host, connection, pushes, states, signIn } = setup();
    connection.start();
    await signIn();
    for (const data of ['{"t":', 'null', '7', '[]', '{}', '{"t":"toString"}', '{"t":"box"}']) {
      host.socket.onmessage?.({ data });
    }
    host.socket.onmessage?.({ data: '{"re":99,"ok":true,"out":null}' });
    host.socket.push({ t: 'box.gone', box: 'b1' });
    expect(pushes).toEqual([{ t: 'box.gone', box: 'b1' }]);
    expect(states).toEqual(['online']);
  });

  test('an answer that is none is a refusal, and the connection goes on', async () => {
    const { host, connection, states, signIn } = setup();
    connection.start();
    await signIn();
    const dirs = failure(connection.call('box.clone', { box: 'b1', repo: 'acme/shop' }));
    await host.socket.answer('box.clone', { path: 5 });
    expect(await dirs).toBe('bad_answer');
    const said = failure(connection.call('box.dirs', { box: 'b1' }));
    const re = host.socket.last('box.dirs')?.id;
    host.socket.onmessage?.({ data: JSON.stringify({ re, ok: false, error: 'no' }) });
    expect(await said).toBe('bad_answer');
    expect(states).toEqual(['online']);
  });

  test('a greeting that is none is a lost connection, and it is tried again', async () => {
    const { host, connection, states, why, snapshots } = setup();
    connection.start();
    host.socket.onopen?.();
    await settle();
    await host.socket.answer('hello', { boxes: [] });
    expect(states).toEqual(['lost']);
    expect(why[0]?.code).toBe('bad_answer');
    expect(snapshots).toEqual([]);
    await host.pass(1000);
    expect(host.sockets).toHaveLength(2);
  });

  test('nothing is heard before it has said who it is, and then nothing of a stranger', async () => {
    const { host, connection, states, why, pushes, terms, snapshots } = setup();
    connection.start();
    host.socket.onopen?.();
    await settle();
    host.socket.push({ t: 'box.gone', box: 'b1' });
    host.socket.term(1, new Uint8Array([65]));
    const waits = failure(connection.call('box.dirs', { box: 'b1' }));
    const relay = { id: 'stranger', name: 'home', version: '1' };
    await host.socket.answer('hello', aSnapshot({ relay }));
    expect([pushes, terms, snapshots]).toEqual([[], [], []]);
    expect(states).toEqual(['refused']);
    expect(why[0]).toEqual({ code: 'relay_changed', message: 'stranger' });
    expect(await waits).toBe('relay_changed');
    expect(host.socket.asked.map(({ t }) => t)).toEqual(['hello']);
    expect(host.socket.closed).toBe(true);
    connection.wake();
    await host.pass(120_000);
    expect(host.sockets).toHaveLength(1);
  });
});

describe('signing in', () => {
  test('a wrong password is final: no other try until somebody types one', async () => {
    const { host, connection, states, why } = setup();
    connection.start({ password: 'nope' });
    host.socket.onopen?.();
    await settle();
    expect(host.socket.last('hello')).toMatchObject({ password: 'nope', token: 't1', notify: 'n' });
    await host.socket.refuse('hello', 'bad_password', 'The password is wrong.');
    expect(states).toEqual(['refused']);
    expect(why[0]?.message).toBe('The password is wrong.');
    await host.pass(120_000);
    connection.wake();
    expect(host.sockets).toHaveLength(1);
    expect(await failure(connection.call('leave', {}))).toBe('offline');

    connection.start({ password: 'right' });
    host.socket.onopen?.();
    await settle();
    expect(host.socket.last('hello')).toMatchObject({ password: 'right' });
    await host.socket.answer('hello', aSnapshot());
    expect(states.at(-1)).toBe('online');
  });

  test('a password is sent once, not again when the connection comes back', async () => {
    const { host, connection, signIn } = setup();
    connection.start({ password: 'right' });
    await signIn();
    host.socket.drop();
    await host.pass(1000);
    host.socket.onopen?.();
    await settle();
    expect(host.socket.last('hello')).not.toHaveProperty('password');
  });

  test('a token the relay does not take is asked for anew', async () => {
    const { host, connection, states } = setup();
    connection.start();
    host.socket.onopen?.();
    await settle();
    await host.socket.refuse('hello', 'bad_token');
    expect(states).toEqual(['lost']);
    await host.pass(1000);
    host.socket.onopen?.();
    await settle();
    expect(host.socket.last('hello')).toMatchObject({ token: 't2' });
    host.socket.drop(4401);
    await host.pass(2000);
    host.socket.onopen?.();
    await settle();
    expect(host.socket.last('hello')).toMatchObject({ token: 't3' });
  });

  test('without a token from the hub it is lost, and tried again', async () => {
    let refuse = true;
    const { host, connection, states } = setup(async () => {
      if (refuse) throw new RangeError('the hub is away');
      return { token: 't', expiresAt: host.time + 3_600_000, notify: '' };
    });
    connection.start();
    host.socket.onopen?.();
    await settle();
    expect(states).toEqual(['lost']);
    refuse = false;
    await host.pass(1000);
    host.socket.onopen?.();
    await settle();
    await host.socket.answer('hello', aSnapshot());
    expect(states.at(-1)).toBe('online');
  });

  test('a machine that says nothing at all is given up after a while', async () => {
    const { host, connection, states } = setup();
    connection.start();
    await host.pass(14_000);
    expect(states).toEqual([]);
    await host.pass(2000);
    expect(states).toEqual(['lost']);
    expect(host.sockets[0]?.closed).toBe(true);
  });
});

describe('a lost connection', () => {
  test('is tried again after pauses that grow, up to half a minute', async () => {
    const { host, connection } = setup();
    connection.start();
    const pauses: number[] = [];
    for (let round = 0; round < 9; round += 1) {
      const before = host.time;
      const sockets = host.sockets.length;
      host.socket.drop();
      while (host.sockets.length === sockets) await host.pass(250);
      pauses.push(host.time - before);
    }
    expect(pauses).toEqual([500, 1000, 2000, 4000, 8000, 16_000, 30_000, 30_000, 30_000]);
  });

  test('without a network it is the device that is offline, not the relay', async () => {
    const { host, connection, why } = setup();
    connection.start();
    host.socket.drop();
    host.network = false;
    await host.pass(1000);
    host.socket.drop();
    expect(why.map((each) => each?.code)).toEqual(['unreachable', 'no_network']);
  });

  test('is tried at once when the network is back', async () => {
    const { host, connection, signIn } = setup();
    connection.start();
    for (let round = 0; round < 6; round += 1) {
      host.socket.drop();
      connection.wake();
    }
    expect(host.sockets).toHaveLength(7);
    await signIn();
    host.socket.drop();
    await host.pass(500);
    expect(host.sockets).toHaveLength(8);
  });

  test('rejects what was asked and not answered: nobody knows whether it was done', async () => {
    const { host, connection, signIn } = setup();
    connection.start();
    await signIn();
    const said = failure(connection.call('session.say', { session: 's', text: 'go' }));
    host.socket.drop();
    expect(await said).toBe('interrupted');
  });

  test('keeps requests for a few seconds and sends them when it is back', async () => {
    const { host, connection, signIn } = setup();
    connection.start();
    const early = connection.call('box.setup', { box: 'b' });
    await signIn();
    expect(host.socket.last('box.setup')).toMatchObject({ box: 'b' });
    await host.socket.answer('box.setup', null);
    expect(await early).toBeNull();

    host.socket.drop();
    const late = failure(connection.call('box.setup', { box: 'b' }));
    host.socket.onclose = null;
    await host.pass(8000);
    expect(await late).toBe('offline');
  });

  test('that died without a word is found out by asking', async () => {
    const { host, connection, states, signIn } = setup();
    connection.start();
    await signIn();
    await host.pass(44_000);
    host.socket.push({ t: 'box.gone', box: 'x' });
    await host.pass(40_000);
    expect(host.socket.last('renew')).toBeUndefined();
    await host.pass(6000);
    expect(host.socket.last('renew')).toMatchObject({ token: 't1' });
    expect(states.at(-1)).toBe('online');
    await host.pass(5000);
    // It may only be slow: another one is dialled, and this one is still listened to.
    expect(host.sockets).toHaveLength(2);
    expect(states.at(-1)).toBe('online');
    await host.pass(12_000);
    expect(states.at(-1)).toBe('lost');
    expect(host.sockets.slice(0, 2).map(({ closed }) => closed)).toEqual([true, true]);
  });

  test('that slept with the laptop is made anew at once, and nobody is told it is lost', async () => {
    const { host, connection, states, signIn } = setup();
    connection.start();
    await signIn();
    // Timers stood still, or the silence would have been looked into long ago.
    host.time += 3_600_000;
    connection.wake();
    expect(host.sockets).toHaveLength(2);
    expect(states.at(-1)).toBe('connecting');
    await signIn();
    expect(states).toEqual(['online', 'connecting', 'online']);
  });

  test('that began before the sleep and got nowhere is begun again', async () => {
    const { host, connection } = setup();
    connection.start();
    connection.wake();
    // Only just begun: let it.
    expect(host.sockets).toHaveLength(1);
    host.time += 600_000;
    connection.wake();
    expect(host.sockets).toHaveLength(2);
  });

  test('that misses once more after waking is tried again soon, not after the old pause', async () => {
    const { host, connection } = setup();
    connection.start();
    for (let round = 0; round < 8; round += 1) {
      host.socket.drop();
      await host.pass(30_000);
    }
    host.socket.drop();
    connection.wake();
    // The network is not there yet.
    host.socket.drop();
    const sockets = host.sockets.length;
    await host.pass(500);
    expect(host.sockets).toHaveLength(sockets + 1);
  });

  test('that changed networks is found out within seconds of waking', async () => {
    const { host, connection, states, pushes, signIn } = setup();
    connection.start();
    await signIn();
    connection.wake();
    const asked = failure(connection.call('box.dirs', { box: 'b' }));
    await host.pass(2500);
    expect(host.sockets).toHaveLength(2);
    host.socket.onopen?.();
    await settle();
    // Open is not in: the one before may still have the answer.
    expect([host.sockets[0]?.closed, states.at(-1)]).toEqual([false, 'online']);
    host.socket.push({ t: 'box.gone', box: 'early' });
    expect(pushes).toEqual([]);
    await host.socket.answer('hello', aSnapshot());
    expect(host.sockets[0]?.closed).toBe(true);
    expect(await asked).toBe('interrupted');
    expect(states).toEqual(['online', 'connecting', 'online']);
    await host.pass(20_000);
    expect(host.sockets).toHaveLength(2);
  });

  test('that only stalled goes on, and the one dialled beside it is let go', async () => {
    const { host, connection, states, signIn } = setup();
    connection.start();
    await signIn();
    connection.wake();
    const asked = connection.call('box.dirs', { box: 'b' });
    await host.pass(9000);
    const [first, second] = host.sockets;
    // Whoever comes back once more meanwhile changes nothing.
    connection.wake();
    expect(host.sockets).toHaveLength(2);
    for (const name of ['renew', 'box.dirs'] as const) {
      const re = first?.last(name)?.id;
      first?.onmessage?.({
        data: JSON.stringify({ re, ok: true, out: name === 'renew' ? null : [] }),
      });
    }
    expect(await asked).toEqual([]);
    expect([first?.closed, second?.closed]).toEqual([false, true]);
    second?.onopen?.();
    await host.pass(30_000);
    expect(states).toEqual(['online']);
    expect(host.sockets).toHaveLength(2);
  });

  test('that is silent outlives another one that comes to nothing, but not a network that is gone', async () => {
    const { host, connection, states, signIn } = setup();
    connection.start();
    await signIn();
    connection.wake();
    await host.pass(2500);
    host.socket.onopen?.();
    await settle();
    // Signed in just before the first one speaks again: its answer is nobody's any more.
    const [first, second] = host.sockets;
    first?.push({ t: 'box.gone', box: 'x' });
    expect(second?.closed).toBe(true);
    await second?.answer('hello', aSnapshot());
    expect(states).toEqual(['online']);

    await host.pass(2500);
    host.sockets.at(-1)?.drop();
    expect([first?.closed, states.at(-1)]).toEqual([false, 'online']);
    await host.pass(12_000);
    expect(states.at(-1)).toBe('lost');

    await host.pass(1000);
    await signIn();
    connection.wake();
    await host.pass(2500);
    host.network = false;
    host.socket.drop();
    expect(states.at(-1)).toBe('lost');
  });

  /** One that fell silent, and another that is signing in beside it. */
  const signingIn = async () => {
    const it = setup();
    it.connection.start();
    await it.signIn();
    it.connection.wake();
    const asked = failure(it.connection.call('box.dirs', { box: 'b' }));
    await it.host.pass(2500);
    const [first, second] = it.host.sockets;
    if (first === undefined || second === undefined) expect.unreachable('no second connection');
    second.onopen?.();
    await settle();
    return { ...it, asked, first, second };
  };

  test('that ends while another signs in leaves the place to that one', async () => {
    const { host, connection, states, asked, first, second } = await signingIn();
    first.drop();
    expect(await asked).toBe('interrupted');
    expect([second.closed, states.at(-1)]).toEqual([false, 'connecting']);
    const later = connection.call('box.dirs', { box: 'b' });
    await second.answer('hello', aSnapshot());
    await second.answer('box.dirs', []);
    expect(await later).toEqual([]);
    expect(states).toEqual(['online', 'connecting', 'online']);
    expect(host.sockets).toHaveLength(2);
  });

  test('that ends for another which then says nothing is lost in the time that one had', async () => {
    const { host, states, first } = await signingIn();
    await host.pass(6000);
    first.drop();
    await host.pass(7000);
    expect(states).toEqual(['online', 'connecting', 'lost']);
  });

  test('hears no answer to its questions from another that is not in yet', async () => {
    const { asked, first, second, pushes, terms } = await signingIn();
    const re = first.last('box.dirs')?.id;
    const why = { code: 'forged', message: 'No.' };
    second.onmessage?.({ data: JSON.stringify({ re, ok: false, why }) });
    second.push({ t: 'box.gone', box: 'x' });
    second.onmessage?.({ data: termFrame(1, new Uint8Array([65])).buffer });
    await second.answer(
      'hello',
      aSnapshot({ relay: { id: 'stranger', name: 'home', version: '1' } }),
    );
    expect([first.closed, second.closed, pushes, terms]).toEqual([false, true, [], []]);
    first.onmessage?.({ data: JSON.stringify({ re, ok: true, out: [] }) });
    expect(await asked).toBe('it worked');
  });

  test('that is slow and speaks is not cut when somebody comes back to the tab', async () => {
    const { host, connection, states, signIn } = setup();
    connection.start();
    await signIn();
    connection.wake();
    // A build that writes a lot over a phone's network: the answer waits behind it.
    for (let round = 0; round < 12; round += 1) {
      await host.pass(250);
      host.socket.onmessage?.({ data: termFrame(1, new Uint8Array(64)).buffer });
    }
    expect(states).toEqual(['online']);
    // Then it falls silent.
    expect(host.sockets).toHaveLength(1);
    await host.pass(5000);
    expect(host.sockets).toHaveLength(2);
  });

  test('that is alive answers and stays', async () => {
    const { host, connection, states, signIn } = setup();
    connection.start();
    await signIn();
    connection.wake();
    await host.socket.answer('renew', null);
    await host.pass(40_000);
    expect(states.at(-1)).toBe('online');
    expect(host.sockets).toHaveLength(1);
  });
});

describe('while it is there', () => {
  test('the token is changed before it runs out, and a hub that is away does not end it', async () => {
    let away = false;
    let given = 0;
    const { host, connection, states } = setup(async () => {
      if (away) throw new RangeError('away');
      given += 1;
      return { token: `t${given}`, expiresAt: host.time + 600_000, notify: '' };
    });
    connection.start();
    host.socket.onopen?.();
    await settle();
    await host.socket.answer('hello', aSnapshot());
    const alive = async (ms: number): Promise<void> => {
      for (let gone = 0; gone < ms; gone += 10_000) {
        host.socket.push({ t: 'box.gone', box: 'x' });
        await host.pass(10_000);
      }
    };
    await alive(310_000);
    expect(host.socket.last('renew')).toMatchObject({ token: 't2' });
    await host.socket.answer('renew', null);
    away = true;
    await alive(310_000);
    expect(states.at(-1)).toBe('online');
    expect(await connection.token()).toBe('t2');
  });

  test('pushes, answers, refusals and terminal bytes find their way', async () => {
    const { host, connection, pushes, terms, signIn } = setup();
    connection.start();
    await signIn();
    expect(connection.online).toBe(true);
    host.socket.push({ t: 'session.gone', session: 's' });
    expect(pushes).toEqual([{ t: 'session.gone', session: 's' }]);
    host.socket.term(7, new TextEncoder().encode('ls'));
    host.socket.onmessage?.({ data: new ArrayBuffer(2) });
    expect(terms).toEqual([[7, 'ls']]);
    const refused = failure(connection.call('box.clone', { box: 'b', repo: 'no/no' }));
    await host.socket.refuse('box.clone', 'not_found');
    expect(await refused).toBe('not_found');
    connection.sendTerm(7, new TextEncoder().encode('q'));
    expect(readTermFrame(host.socket.bytes[0] ?? new Uint8Array())?.term).toBe(7);
  });

  test('stopped, it is quiet for good', async () => {
    const { host, connection, states } = setup();
    connection.start();
    const waiting = failure(connection.call('leave', {}));
    const socket = host.socket;
    connection.stop();
    expect(await waiting).toBe('offline');
    socket.drop();
    connection.start();
    connection.wake();
    connection.sendTerm(1, new Uint8Array());
    await host.pass(60_000);
    expect(states).toEqual([]);
    expect(host.sockets).toHaveLength(1);
  });
});
