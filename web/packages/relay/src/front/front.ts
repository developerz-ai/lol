// TLS for a relay on a machine of its own: Caddy in front, with a certificate it gets and renews.
// When one name is refused the next is tried, and the first that works is the relay's address.
import { writeFileSync } from 'node:fs';
import { isIP } from 'node:net';
import { join } from 'node:path';
import { connect } from 'node:tls';
import { caddyfile, type Refusal, readSaid } from './caddy';

export interface Child {
  readonly exited: Promise<number>;
  readonly stderr: ReadableStream<Uint8Array>;
  kill(signal: 'SIGTERM'): void;
}

export interface FrontOptions {
  /** Best first. */
  readonly hosts: readonly string[];
  readonly port: number;
  readonly data: string;
  readonly tmp: string;
  readonly acme: string | null;
  readonly log: (line: string) => void;
  /** Why there is no certificate yet, for whoever waits for one. */
  readonly waits: (why: string) => void;
  readonly spawn?: (command: readonly string[]) => Child;
  readonly sleep?: (millis: number) => Promise<void>;
  /** Whether a TLS handshake for this host works, which it does as soon as there is a certificate. */
  readonly answers?: (host: string) => Promise<boolean>;
}

export interface Front {
  /** The host that got its certificate. Waits for ever when none does: Caddy asks again by itself. */
  readonly ready: Promise<string>;
  stop(): Promise<void>;
}

const spawnCaddy = (command: readonly string[]): Child =>
  Bun.spawn([...command], { stdin: 'ignore', stdout: 'ignore', stderr: 'pipe' });

export const handshake = (host: string, port = 443): Promise<boolean> =>
  new Promise((resolve) => {
    const socket = connect({
      host: '127.0.0.1',
      port,
      ...(isIP(host) === 0 ? { servername: host } : {}),
      // Whether there is one is the question; who signed it is for the browser to judge.
      rejectUnauthorized: false,
      timeout: 5_000,
    });
    const end = (answer: boolean) => () => {
      socket.destroy();
      resolve(answer);
    };
    socket.once('secureConnect', end(true));
    socket.once('timeout', end(false));
    socket.once('error', end(false));
  });

const LOOK = 1_000;
const LONGEST = 60_000;

/** One Caddy for one host, started again when it ends. */
class Run {
  readonly refused: Promise<Refusal>;
  private refuse: (refusal: Refusal) => void = () => {};
  private child: Child | null = null;
  private over = false;

  constructor(
    private readonly host: string,
    private readonly options: FrontOptions,
  ) {
    this.refused = new Promise((resolve) => {
      this.refuse = resolve;
    });
    void this.keep();
  }

  private async keep(): Promise<void> {
    const { host, options } = this;
    const { log, tmp, data, port, acme } = options;
    const sleep = options.sleep ?? Bun.sleep;
    const file = join(tmp, 'Caddyfile');
    writeFileSync(file, caddyfile({ host, port, acme, storage: join(data, 'caddy') }));
    for (let pause = 1_000; !this.over; pause = Math.min(LONGEST, pause * 2)) {
      const child = (options.spawn ?? spawnCaddy)([
        ...['caddy', 'run', '--config', file],
        ...['--adapter', 'caddyfile'],
      ]);
      this.child = child;
      await this.listen(child.stderr);
      const code = await child.exited;
      if (this.over) return;
      log(`caddy ended with ${code} and starts again`);
      await sleep(pause);
    }
  }

  private async listen(stderr: ReadableStream<Uint8Array>): Promise<void> {
    let rest = '';
    const decoder = new TextDecoder();
    for await (const bytes of stderr) {
      const lines = (rest + decoder.decode(bytes, { stream: true })).split('\n');
      rest = lines.pop() ?? '';
      if (this.over) continue; // read to its end, but what it says while it stops is no news
      for (const text of lines) {
        const { line, refusal } = readSaid(this.host, text);
        if (line !== null) this.options.log(line);
        if (refusal === null) continue;
        this.options.waits(refusal.why);
        this.refuse(refusal);
      }
    }
  }

  async stop(): Promise<void> {
    this.over = true;
    this.child?.kill('SIGTERM');
    await this.child?.exited;
  }
}

export const startFront = (options: FrontOptions): Front => {
  const { hosts, log } = options;
  const answers = options.answers ?? ((host) => handshake(host));
  const sleep = options.sleep ?? Bun.sleep;
  let stopping = false;
  let run: Run | null = null;

  /** Until it has a certificate, or is refused one (`null`). */
  const settle = async (host: string, refused: Promise<Refusal | null>) => {
    let refusal: Refusal | null = null;
    void refused.then((said) => {
      refusal = said;
    });
    while (!stopping && refusal === null) {
      if (await answers(host)) return { host, refusal: null };
      await sleep(LOOK);
    }
    return { host: null, refusal };
  };

  const choose = async (): Promise<string | null> => {
    for (const host of hosts) {
      if (stopping) return null;
      run = new Run(host, options);
      const settled = await settle(host, run.refused);
      if (settled.host !== null || stopping) return settled.host;
      const refusal = settled.refusal as Refusal | null;
      if (hosts.length === 1) break; // it keeps running, and asking
      await run.stop();
      if (refusal?.machine) break;
    }
    // None works now. The best one goes on: Caddy asks for it again, with growing pauses.
    const [best] = hosts;
    if (best === undefined || stopping) return null;
    if (hosts.length > 1) {
      log(`no name got a certificate; ${best} is tried again until it does`);
      run = new Run(best, options);
    }
    return (await settle(best, new Promise(() => {}))).host;
  };

  return {
    ready: new Promise((resolve) => {
      void choose().then((host) => {
        if (host !== null) resolve(host);
      });
    }),
    async stop() {
      stopping = true;
      await run?.stop();
    },
  };
};
