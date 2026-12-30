// Something between the relay and a test server that behaves as a network, or a server in trouble,
// does: it can stand still, and it never hangs up by itself.
import { connect, createServer, type Socket } from 'node:net';

export interface TestFront<T> extends AsyncDisposable {
  /** The server, as it is reached through here. */
  readonly sshd: T;
  /** Resolves when the other end has let go of all its sockets, and not only said goodbye. */
  released(): Promise<void>;
  /** From now on nothing goes through, and nobody is told. */
  stand(): void;
  /** Keeps back what is said, and passes it on once it is told so with `false`. */
  hold(on: boolean): void;
  /** From now on it hangs up on whoever speaks, as a server does that is starting up. */
  cut(): void;
  /** Hangs up on everybody, and on whoever comes, until it is told otherwise. */
  shut(on: boolean): void;
}

/** The port is read with each connection: what stands behind it can be another one by then. */
export const frontOf = async <T extends { readonly port: number }>(
  sshd: T,
): Promise<TestFront<T>> => {
  const open = new Set<Socket>();
  const others = new Set<Socket>();
  let stands = false;
  let cuts = false;
  let isShut = false;
  let holds = false;
  const server = createServer({ allowHalfOpen: true }, (socket) => {
    if (isShut) {
      socket.destroy();
      return;
    }
    const other = connect(sshd.port, '127.0.0.1');
    others.add(other);
    open.add(socket);
    socket.on('data', (bytes) => {
      if (cuts) socket.destroy();
      else if (!stands) other.write(bytes);
    });
    other.on('data', (bytes) => stands || socket.write(bytes));
    for (const each of [socket, other]) each.on('error', () => undefined);
    other.on('close', () => others.delete(other));
    if (holds) socket.pause();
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
    hold: (on) => {
      holds = on;
      for (const socket of open) on ? socket.pause() : socket.resume();
    },
    cut: () => {
      cuts = true;
    },
    shut: (on) => {
      isShut = on;
      if (on) for (const socket of open) socket.destroy();
    },
    [Symbol.asyncDispose]: async () => {
      for (const socket of [...open, ...others]) socket.destroy();
      await new Promise<void>((resolve) => server.close(() => resolve()));
    },
  };
};
