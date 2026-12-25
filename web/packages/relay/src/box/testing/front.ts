// Something between the relay and a test server that behaves as a network, or a server in trouble,
// does: it can stand still, and it never hangs up by itself.
import { connect, createServer, type Socket } from 'node:net';
import type { Sshd } from './sshd';

export interface TestFront extends AsyncDisposable {
  /** The server, as it is reached through here. */
  readonly sshd: Sshd;
  /** Resolves when the other end has let go of all its sockets, and not only said goodbye. */
  released(): Promise<void>;
  /** From now on nothing goes through, and nobody is told. */
  stand(): void;
}

export const frontOf = async (sshd: Sshd): Promise<TestFront> => {
  const open = new Set<Socket>();
  const others = new Set<Socket>();
  let stands = false;
  const server = createServer({ allowHalfOpen: true }, (socket) => {
    const other = connect(sshd.port, '127.0.0.1');
    others.add(other);
    open.add(socket);
    socket.on('data', (bytes) => stands || other.write(bytes));
    other.on('data', (bytes) => stands || socket.write(bytes));
    for (const each of [socket, other]) each.on('error', () => undefined);
    socket.on('close', () => {
      open.delete(socket);
      other.destroy();
    });
  });
  await new Promise<void>((resolve) => server.listen(0, '127.0.0.1', () => resolve()));
  return {
    sshd: { ...sshd, port: (server.address() as { port: number }).port },
    released: async () => {
      // What is written to a socket nobody has any more is refused, and that closes this end.
      while (open.size > 0) {
        for (const socket of open) socket.write('x');
        await Bun.sleep(5);
      }
    },
    stand: () => {
      stands = true;
    },
    [Symbol.asyncDispose]: async () => {
      for (const socket of [...open, ...others]) socket.destroy();
      await new Promise<void>((resolve) => server.close(() => resolve()));
    },
  };
};
