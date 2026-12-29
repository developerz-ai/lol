import { expect, setDefaultTimeout, test } from 'bun:test';
import { connect } from 'node:net';
import { census } from '../../testing/census';
import { frontOf } from './front';

setDefaultTimeout(120_000); // to count what is there takes seconds on a machine that is busy

test('a front keeps nothing of a connection that is over', async () => {
  await using front = await frontOf({ port: 9 }); // nobody is there: each ends at once
  const sockets = (): number => census().Socket ?? 0;
  const before = sockets();
  for (let n = 0; n < 40; n += 1) {
    const socket = connect(front.sshd.port, '127.0.0.1');
    await new Promise((resolve) => socket.once('connect', resolve));
    socket.resetAndDestroy(); // over for both sides, and not only a goodbye
  }
  await Bun.sleep(100);
  expect(sockets() - before).toBeLessThan(10);
});
