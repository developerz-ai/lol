// An SSH server in this process for the tests: it runs what it is asked to for real, as this user,
// but in a home of its own under a temporary directory, so a test reaches no network and no real
// home. tmux gets its sockets from there too.
import { existsSync, readFileSync } from 'node:fs';
import { mkdir, mkdtemp, readdir, readFile, rename, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import type { Connection, ServerChannel, Session } from 'ssh2';
import { Server, utils } from 'ssh2';
import { fingerprintOf, hostKeyText } from '../ssh/connect';

export interface SshdOptions {
  /** `publickey` for the keys in `accept`, `password` for `password`. */
  readonly methods?: readonly ('publickey' | 'password' | 'keyboard-interactive')[];
  readonly password?: string;
  /** Goes by the home's authorized_keys as well, read at each sign-in as a real one does. */
  readonly readsKeys?: boolean;
  /** Channels a connection may have at once. */
  readonly maxSessions?: number;
  readonly env?: Readonly<Record<string, string>>;
}

export interface Sshd extends AsyncDisposable {
  readonly port: number;
  readonly home: string;
  readonly hostKey: string;
  readonly fingerprint: string;
  /** What is told of each sign-in tried, in order: `publickey ok`, `password no`. */
  readonly logins: string[];
  /** Commands run, terminals included. */
  readonly commands: string[];
  /** Public keys that may sign in, whatever its files say. */
  readonly accept: Set<string>;
  readonly env: Record<string, string>;
  connections(): number;
  /** Cuts every connection as a dead network does, without a word. */
  cut(): void;
  /** Takes no new connection until called again with `true`. */
  listen(on: boolean): Promise<void>;
  /** The file in the home, whole; `null` when there is none. */
  read(path: string): Promise<string | null>;
  /** The file is there whole or not at all. */
  write(path: string, text: string, mode?: number): Promise<void>;
  /** Waits until the file in the home ends in `text`. */
  ends(path: string, text: string): Promise<void>;
  /** Runs a command there without SSH, for a test to look at things. */
  shell(command: string): Promise<string>;
}

export const makeTestKey = (): { readonly privateKey: string; readonly publicKey: string } => {
  const pair = utils.generateKeyPairSync('ed25519');
  return { privateKey: pair.private, publicKey: pair.public.trim() };
};

/** What could change the machine the tests run on, also where they run as root. */
const NOT_HERE = [
  ...['sudo', 'apt-get', 'apt-cache', 'dpkg', 'dnf', 'pacman', 'docker', 'loginctl'],
  ...['systemctl', 'systemd-run', 'journalctl', 'fallocate', 'mkswap', 'swapon', 'earlyoom'],
];

/** No test leaves this machine: what it loads from is a file. */
const CURL = `#!/bin/sh
case "$*" in *file://*) PATH=/usr/local/bin:/usr/bin:/bin exec curl "$@" ;; esac
exit 6
`;

const left = new Set<() => Promise<void>>();

/**
 * Closes the servers nobody has closed: a test that ran out of time does not come to that. A test
 * file says `afterAll(closeLeft)`; not here, as this file is imported outside of tests too.
 */
export const closeLeft = async (): Promise<void> => {
  for (const close of left) await close();
};

const sameKey = (accept: readonly string[], blob: Buffer): boolean => {
  const wanted = blob.toString('base64');
  return accept.some((line) => line.split(' ')[1] === wanted);
};

/**
 * Ends all that runs with this home, tmux servers too: a loop that waits for a file there would go
 * on for days once the folder is gone, and one that writes would make it again.
 */
const endAll = async (home: string): Promise<void> => {
  for (let found = true; found; ) {
    found = false;
    for (const pid of await readdir('/proc').catch(() => [])) {
      if (!/^\d+$/.test(pid)) continue;
      const env = await readFile(`/proc/${pid}/environ`, 'utf8').catch(() => ''); // somebody else's
      if (!env.split('\0').includes(`HOME=${home}`)) continue;
      found = true;
      try {
        process.kill(Number(pid), 'SIGKILL');
      } catch {
        // It has ended meanwhile.
      }
    }
  }
};

/** Done to the input of a program that may have ended: it wants none then, and that is no error. */
const tried = (act: () => number | Promise<number>): Promise<unknown> | null => {
  try {
    const done = act();
    return done instanceof Promise ? done.catch(() => undefined) : null;
  } catch {
    return null;
  }
};

export const startSshd = async (options: SshdOptions = {}): Promise<Sshd> => {
  const home = await mkdtemp(join(tmpdir(), 'lol-box-'));
  await mkdir(join(home, 'bin'));
  for (const name of NOT_HERE) {
    await writeFile(join(home, 'bin', name), '#!/bin/sh\nexit 1\n', { mode: 0o755 });
  }
  await writeFile(join(home, 'bin', 'curl'), CURL, { mode: 0o755 });
  const pair = utils.generateKeyPairSync('ed25519');
  const parsed = utils.parseKey(pair.public);
  if (parsed instanceof Error) throw parsed;
  const methods = options.methods ?? ['publickey'];
  const env: Record<string, string> = {
    // Not this machine's own: a `lol` in somebody's home would be updated by the setup under test.
    PATH: `${home}/bin:/usr/local/bin:/usr/bin:/bin`,
    HOME: home,
    USER: 'dev',
    SHELL: '/bin/bash',
    TMUX_TMPDIR: home,
    // Not the docker of the machine the tests run on.
    DOCKER_HOST: `unix://${home}/no-docker.sock`,
    // No user bus there: nothing of a test runs under this machine's own systemd.
    XDG_RUNTIME_DIR: `${home}/run`,
    ...options.env,
  };
  const open = new Set<{ end(): void; destroy(): void }>();
  const sshd = {
    logins: [] as string[],
    commands: [] as string[],
    accept: new Set<string>(),
  };

  const run = (
    channel: ServerChannel,
    command: string,
    size: { cols: number; rows: number } | null,
  ) => {
    sshd.commands.push(command);
    const cwd = home;
    if (size !== null) return runInTerminal(channel, command, size, env, cwd);
    const child = Bun.spawn(['bash', '-c', command], {
      env,
      cwd,
      stdin: 'pipe',
      stdout: 'pipe',
      stderr: 'pipe',
    });
    let gone = false;
    channel.on('data', (bytes: Buffer) => {
      if (gone) return;
      const written = tried(() => child.stdin.write(bytes));
      const flushed = tried(() => child.stdin.flush());
      // As a real one: while the program does not read, no more is taken in.
      if (written === null && flushed === null) return;
      channel.pause();
      void Promise.all([written, flushed]).then(() => channel.resume());
    });
    channel.on('end', () => void tried(() => child.stdin.end()));
    channel.on('close', () => {
      gone = true;
      // As sshd does it: its pipes close, and what still writes gets a SIGPIPE.
      void tried(() => child.stdin.end());
    });
    const pump = async (from: ReadableStream<Uint8Array>, to: NodeJS.WritableStream) => {
      const reader = from.getReader();
      // At once, and not with the next bytes: those are what it must not get rid of.
      channel.once('close', () => void reader.cancel());
      for (;;) {
        const { value, done } = await reader.read();
        if (done || gone) break;
        if (to.write(value)) continue;
        await new Promise<void>((resolve) => {
          to.once('drain', resolve);
          channel.once('close', resolve);
        });
      }
    };
    void Promise.all([pump(child.stdout, channel), pump(child.stderr, channel.stderr)])
      .then(() => child.exited)
      .then((code) => {
        if (gone) return;
        channel.exit(code);
        channel.end();
      });
    return undefined;
  };

  const session = (accept: () => Session, state: { channels: number }) => {
    const each = accept();
    let size: { cols: number; rows: number } | null = null;
    let resize = (_cols: number, _rows: number): void => undefined;
    state.channels += 1;
    each.on('close', () => {
      state.channels -= 1;
    });
    each.on('pty', (yes, _no, info) => {
      size = { cols: info.cols, rows: info.rows };
      yes?.();
    });
    each.on('window-change', (yes, _no, info) => {
      resize(info.cols, info.rows);
      yes?.();
    });
    each.on('exec', (yes, _no, info) => {
      const terminal = run(yes(), info.command, size);
      if (terminal !== undefined) resize = terminal;
    });
  };

  const keysInHome = (): readonly string[] => {
    const file = join(home, '.ssh/authorized_keys');
    return options.readsKeys && existsSync(file) ? readFileSync(file, 'utf8').split('\n') : [];
  };

  const serve = (client: Connection): void => {
    const state = { channels: 0 };
    client.on('authentication', (ctx) => {
      if (ctx.method === 'none') return ctx.reject([...methods]);
      if (!methods.some((method) => method === ctx.method)) return ctx.reject([...methods]);
      let ok = false;
      if (ctx.method === 'publickey') {
        ok = sameKey([...sshd.accept, ...keysInHome()], ctx.key.data);
        // The first of two rounds only asks whether the key would do.
        if (ok && ctx.signature === undefined) return ctx.accept();
      } else if (ctx.method === 'password') {
        ok = ctx.password === options.password;
      } else if (ctx.method === 'keyboard-interactive') {
        ctx.prompt([{ prompt: 'Password: ', echo: false }], (answers) => {
          const right = answers?.[0] === options.password;
          sshd.logins.push(`keyboard-interactive ${right ? 'ok' : 'no'}`);
          if (right) ctx.accept();
          else ctx.reject([...methods]);
        });
        return undefined;
      }
      sshd.logins.push(`${ctx.method} ${ok ? 'ok' : 'no'}`);
      return ok ? ctx.accept() : ctx.reject([...methods]);
    });
    client.on('ready', () => {
      client.on('session', (accept, reject) => {
        if (state.channels >= (options.maxSessions ?? 10)) return reject();
        return session(accept as () => Session, state);
      });
    });
    client.on('error', () => undefined);
  };

  const server = new Server({ hostKeys: [pair.private] }, serve);
  const inner = (server as unknown as { _srv: import('node:net').Server })._srv;
  inner.on('connection', (socket) => {
    open.add(socket);
    socket.on('close', () => open.delete(socket));
  });
  await new Promise<void>((resolve) => server.listen(0, '127.0.0.1', () => resolve()));
  const port = (server.address() as { port: number }).port;

  const shell = async (command: string): Promise<string> => {
    const child = Bun.spawn(['bash', '-c', command], { env, cwd: home, stderr: 'pipe' });
    const text = await new Response(child.stdout).text();
    await child.exited;
    return text;
  };

  const read = async (path: string): Promise<string | null> => {
    try {
      return await readFile(join(home, path), 'utf8');
    } catch (error) {
      // Not asked before: it can go between the question and the reading.
      if ((error as NodeJS.ErrnoException).code === 'ENOENT') return null;
      throw error;
    }
  };

  const close = async (): Promise<void> => {
    left.delete(close);
    for (const socket of open) socket.destroy();
    if (inner.listening) await new Promise<void>((resolve) => inner.close(() => resolve()));
    await endAll(home);
    await rm(home, { recursive: true, force: true });
  };
  left.add(close);

  return {
    ...sshd,
    port,
    home,
    env,
    hostKey: hostKeyText(parsed.getPublicSSH()),
    fingerprint: fingerprintOf(parsed.getPublicSSH()),
    connections: () => open.size,
    cut: () => {
      for (const socket of open) socket.destroy();
    },
    listen: (on) =>
      new Promise<void>((resolve) => {
        if (on) inner.listen(port, '127.0.0.1', () => resolve());
        else {
          inner.close(() => resolve());
          for (const socket of open) socket.destroy();
        }
      }),
    read,
    ends: async (path, text) => {
      // A watcher would miss what is written between the look and the watch.
      while (!(await read(path))?.endsWith(text)) await Bun.sleep(5);
    },
    write: async (path, text, mode = 0o600) => {
      const file = join(home, path);
      await mkdir(dirname(file), { recursive: true });
      // Whole at once: what runs there may look at it at any moment.
      await writeFile(`${file}.new`, text, { mode });
      await rename(`${file}.new`, file);
    },
    shell,
    [Symbol.asyncDispose]: close,
  };
};

/** A command in a real terminal; returns what resizes it. */
const runInTerminal = (
  channel: ServerChannel,
  command: string,
  size: { cols: number; rows: number },
  env: Record<string, string>,
  cwd: string,
): ((cols: number, rows: number) => void) => {
  let gone = false;
  const child = Bun.spawn(['bash', '-c', command], {
    env: { ...env, TERM: 'xterm-256color' },
    cwd,
    terminal: {
      ...size,
      data: (_terminal, bytes) => {
        if (!gone) channel.write(Buffer.from(bytes));
      },
    },
  });
  channel.on('data', (bytes: Buffer) => child.terminal?.write(bytes));
  channel.on('close', () => {
    gone = true;
    child.kill('SIGHUP');
    child.terminal?.close();
  });
  void child.exited.then((code) => {
    if (gone) return;
    channel.exit(code);
    channel.end();
  });
  return (cols, rows) => child.terminal?.resize(cols, rows);
};
