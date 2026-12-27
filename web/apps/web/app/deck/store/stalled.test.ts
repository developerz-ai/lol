// A line that says nothing for a while: slept, changed, stalled or dead.
import { describe, expect, test } from 'bun:test';
import { termFrame } from '@web/protocol';
import { failure, setup } from '../../../test/connection';
import { aSnapshot, settle } from '../../../test/relay';

describe('a silent connection', () => {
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

  test('that was idle for long and ends: who comes back to the tab does not begin anew', async () => {
    const { host, connection, states, signIn } = setup();
    connection.start();
    await signIn();
    while (host.sockets.length === 1) await host.pass(1000);
    const [first, second] = host.sockets;
    first?.drop();
    connection.wake();
    expect([second?.closed, host.sockets.length]).toEqual([false, 2]);
    await signIn();
    expect(states).toEqual(['online', 'connecting', 'online']);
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
});
