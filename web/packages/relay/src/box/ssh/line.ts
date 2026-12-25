// The line to one box: a connection that is kept, comes back after a loss, and has room for as many
// channels as are asked for (sshd allows ten per connection, so more connections are opened then).
import type { Problem } from '@web/protocol';
import type { ClientChannel } from 'ssh2';
import { problemIn, refuse } from '../../problem';
import { afterMark, BOOT, ptyCommand, scriptBytes } from './command';
import { connect, type Failure, type Opened } from './connect';
import { type Gate, gate as theGate } from './gate';

/** Seconds between tries after a loss. The last one goes on. */
const PAUSES = [1, 2, 5, 10, 20, 30, 60, 120, 300];
/** sshd's `MaxSessions` is 10; a little room for the user's own settings. */
const CHANNELS = 8;
/** Connections to one box, all its terminals and events together. */
const MAX_TRUNKS = 6;
/** What a script may answer, where the caller does not say more. */
const MAX_OUTPUT = 256 * 1024;
/** After a box was let go for talking too much, the pauses begin here. */
const LOUD_TRIES = 4;
const RUN_TIMEOUT_MS = 30_000;
const SPARE_IDLE_MS = 30_000;
/** Scripts that stay end when they hear nothing for five minutes: see `leash` in the scripts. */
const STILL_HERE_MS = 60_000;
const STEADY_MS = 60_000;

export interface LineTarget {
  readonly address: () => Promise<string>;
  readonly port: number;
  readonly user: string;
  readonly key: () => { readonly privateKey: string; readonly publicKey: string };
  readonly pinned: () => string | null;
  readonly pin: (hostKey: string) => void;
}

export interface LineEvents {
  /** Connected. `password`: it took the password, the key is not there yet. */
  up(by: Opened['by']): void;
  /** Not connected. `refused`: it does not try again by itself. */
  down(why: Problem, refused: boolean): void;
}

export interface LineOptions {
  readonly gate?: Gate;
  readonly pauses?: readonly number[];
  readonly timeoutMs?: number;
}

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

/** What a person gives for one attempt. */
export interface OpenWith {
  /** Used in this attempt and then forgotten. */
  readonly password?: string;
  /** The fingerprint of a host key that may take the place of the pinned one. */
  readonly accept?: string;
}

/** What may wait for a server that takes nothing in, on each channel. */
const MAX_WAITING = 1024 * 1024;

/** Why a terminal ends whose server has stopped reading. */
export const STUCK: Problem = {
  code: 'stuck',
  message: 'The server takes nothing in any more, so what was typed did not get there.',
};

/** Writes, unless too much waits there already: `false` then, and nothing of it is written. */
export const put = (channel: ClientChannel, bytes: string | Uint8Array): boolean => {
  if (channel.writableLength + bytes.length > MAX_WAITING) return false;
  channel.write(bytes);
  return true;
};

/** A script that stays: its output, and lines to its standard input. */
export interface Pipe {
  send(line: string): void;
  /** `false`: too much waits there already, and this was not written. */
  write(text: string): boolean;
  pause(): void;
  resume(): void;
  close(): void;
}

export interface PipeSink {
  data(bytes: Buffer): void;
  /** Once; not after `close()`. The exit code, or `null` when the connection was lost. */
  end(code: number | null): void;
  /** Its input is no script's of ours, so an empty line now and then would mean something. */
  readonly quiet?: true;
}

interface Trunk extends Pick<Opened, 'client' | 'hangUp'> {
  used: number;
  room: number;
  idle?: ReturnType<typeof setTimeout>;
}

interface ChannelOptions {
  readonly pty?: { readonly cols: number; readonly rows: number };
  /** This connection and no other. */
  readonly on?: Trunk;
  /** For the server to open it. */
  readonly timeoutMs?: number;
}

const LATE = () => refuse('timeout', 'The server took too long to answer.');
const OFFLINE = () => refuse('offline', 'The server is not connected right now.');

export class Line {
  readonly #target: LineTarget;
  readonly #events: LineEvents;
  readonly #gate: Gate;
  readonly #pauses: readonly number[];
  readonly #timeoutMs: number | undefined;
  /** The first one is the line; the rest are spare, for more channels. */
  #trunks: Trunk[] = [];
  #spare: Promise<void> | null = null;
  #retry: ReturnType<typeof setTimeout> | undefined;
  #still: ReturnType<typeof setInterval> | undefined;
  #tries = 0;
  #since = 0;
  /** Rises with every `open`, `reconnect` and `close`: what an older one still does is dropped. */
  #turn = 0;
  readonly #leashed = new Set<ClientChannel>();

  constructor(target: LineTarget, events: LineEvents, options: LineOptions = {}) {
    this.#target = target;
    this.#events = events;
    this.#gate = options.gate ?? theGate;
    this.#pauses = options.pauses ?? PAUSES;
    this.#timeoutMs = options.timeoutMs;
  }

  get up(): boolean {
    return this.#trunks.length > 0;
  }

  /** Connects, now; drops the connection there was. With something given it is one attempt. */
  open(given: OpenWith = {}): void {
    this.#drop();
    this.#tries = 0;
    void this.#connect(this.#turn, given);
  }

  close(): void {
    this.#drop();
  }

  /** Hangs up on a box that takes too much, and tries it again later, each time after a longer pause. */
  letGo(why: Problem): void {
    if (!this.up) return;
    this.#drop();
    this.#forgive();
    this.#tries = Math.max(this.#tries, LOUD_TRIES);
    this.#events.down(why, false);
    this.#again(this.#turn);
  }

  #drop(): void {
    this.#turn += 1;
    clearTimeout(this.#retry);
    clearInterval(this.#still);
    const trunks = this.#trunks;
    this.#trunks = [];
    this.#leashed.clear();
    for (const { hangUp, idle } of trunks) {
      clearTimeout(idle);
      hangUp();
    }
  }

  async #dial(given: OpenWith = {}): Promise<{ opened: Opened } | { failure: Failure }> {
    let failure: Failure | undefined;
    try {
      const address = await this.#target.address();
      const opened = await this.#gate.pass(`${address} ${this.#target.port}`, (failed) =>
        connect(
          {
            address,
            port: this.#target.port,
            user: this.#target.user,
            ...this.#target.key(),
            pinned: this.#target.pinned(),
            ...given,
            ...(this.#timeoutMs === undefined ? {} : { timeoutMs: this.#timeoutMs }),
          },
          (why) => {
            failure = why;
            failed(why.failures);
          },
        ),
      );
      return { opened };
    } catch (thrown) {
      if (failure !== undefined) return { failure };
      const why = problemIn(thrown);
      // A fault in here, a key that cannot be read for one: trying again does not mend it.
      if (why === null) {
        const message = thrown instanceof Error ? thrown.message : String(thrown);
        return { failure: { why: { code: 'ssh_failed', message }, refused: true, failures: 0 } };
      }
      // The gate or the relay's own rules: no connection was made, so asking again harms nobody.
      if (why.code === 'too_many_tries') this.#tries = this.#pauses.length;
      return { failure: { why, refused: false, failures: 0 } };
    }
  }

  async #connect(turn: number, given: OpenWith = {}): Promise<void> {
    const dialed = await this.#dial(given);
    if (turn !== this.#turn) {
      if ('opened' in dialed) dialed.opened.hangUp();
      return;
    }
    if ('failure' in dialed) {
      const { refused, accepted, why } = dialed.failure;
      if (accepted !== undefined) this.#target.pin(accepted);
      // A person waits for this one: they try again, not we.
      const ends = refused || given.password !== undefined || given.accept !== undefined;
      this.#events.down(why, ends);
      if (!ends && turn === this.#turn) this.#again(turn);
      return;
    }
    const { hostKey, by } = dialed.opened;
    this.#target.pin(hostKey);
    this.#since = performance.now();
    this.#hold(dialed.opened, turn, true);
    this.#still = setInterval(() => {
      // why: not a read; it tells the scripts over there that this end still lives
      for (const channel of this.#leashed) channel.write('\n');
    }, STILL_HERE_MS);
    this.#events.up(by);
  }

  #again(turn: number): void {
    const pause = this.#pauses[Math.min(this.#tries, this.#pauses.length - 1)] ?? 60;
    this.#tries += 1;
    this.#retry = setTimeout(() => void this.#connect(turn), pause * 1000);
  }

  /** One that drops again at once is a server in trouble: the pauses go on growing. */
  #forgive(): void {
    if (performance.now() - this.#since > STEADY_MS) this.#tries = 0;
  }

  #hold({ client, hangUp }: Opened, turn: number, first: boolean): Trunk {
    const trunk: Trunk = { client, hangUp, used: 0, room: CHANNELS };
    this.#trunks.push(trunk);
    client.on('error', () => undefined); // 'close' follows and is what counts
    client.on('close', () => {
      clearTimeout(trunk.idle);
      this.#trunks = this.#trunks.filter((other) => other !== trunk);
      if (!first || turn !== this.#turn) return;
      this.#drop();
      this.#forgive();
      this.#events.down(
        { code: 'offline', message: 'The connection to the server was lost.' },
        false,
      );
      this.#again(this.#turn);
    });
    return trunk;
  }

  /** One more connection, one at a time, for channels the others have no room for. */
  #widen(): Promise<void> {
    this.#spare ??= this.#another()
      .then(() => undefined)
      .finally(() => {
        this.#spare = null;
      });
    return this.#spare;
  }

  async #another(): Promise<Trunk> {
    const turn = this.#turn;
    const dialed = await this.#dial();
    if ('failure' in dialed) {
      const { code, message, fix } = dialed.failure.why;
      throw refuse(code, message, fix);
    }
    if (turn !== this.#turn) {
      dialed.opened.hangUp();
      throw OFFLINE();
    }
    return this.#hold(dialed.opened, turn, false);
  }

  /** Runs a script on a connection made for it, so signed in with the key there is now. */
  async runAnew(script: string, options: RunOptions = {}): Promise<Ran> {
    if (!this.up) throw OFFLINE();
    const trunk = await this.#another();
    try {
      return await this.#run(script, options, trunk);
    } finally {
      trunk.hangUp();
    }
  }

  /** A channel for `command`, on a connection that has room for it. */
  async #channel(
    command: string,
    { pty, on, timeoutMs = RUN_TIMEOUT_MS }: ChannelOptions = {},
  ): Promise<ClientChannel> {
    for (;;) {
      if (!this.up) throw OFFLINE();
      const trunk = on ?? this.#trunks.find((each) => each.used < each.room);
      if (trunk === undefined) {
        if (this.#trunks.length >= MAX_TRUNKS) {
          throw refuse('busy', 'Too much is open on this server at once. Close a terminal first.');
        }
        await this.#widen();
        continue;
      }
      trunk.used += 1;
      clearTimeout(trunk.idle);
      const channel = await new Promise<ClientChannel | 'full' | 'lost' | 'late'>((resolve) => {
        let late = false;
        const timer = setTimeout(() => {
          late = true;
          resolve('late');
        }, timeoutMs);
        const options =
          pty === undefined
            ? {}
            : { pty: { term: 'xterm-256color', cols: pty.cols, rows: pty.rows } };
        try {
          trunk.client.exec(command, options, (error, opened) => {
            clearTimeout(timer);
            if (!late) return resolve(error ? ('reason' in error ? 'full' : 'lost') : opened);
            // Nobody waits for it any more.
            const free = (): void => {
              trunk.used -= 1;
            };
            if (error) return free();
            opened.on('close', free);
            opened.close();
          });
        } catch {
          clearTimeout(timer);
          resolve('lost'); // ssh2 throws for a socket that has just closed
        }
      });
      // Its place stays taken: the server may still open it.
      if (channel === 'late') throw LATE();
      if (channel === 'lost') {
        trunk.used -= 1;
        throw OFFLINE();
      }
      if (channel === 'full') {
        // This server allows fewer than ten: no more than are open now, from here on.
        trunk.used -= 1;
        if (trunk.used === 0) {
          throw refuse(
            'no_channel',
            'The server lets nobody run a command over SSH.',
            'Look for ForceCommand, MaxSessions or a restricted key in its sshd settings.',
          );
        }
        trunk.room = trunk.used;
        continue;
      }
      channel.on('close', () => {
        trunk.used -= 1;
        // Only a spare one that is still there: the channels of one that was cut close after it.
        if (trunk.used > 0 || this.#trunks.indexOf(trunk) < 1) return;
        trunk.idle = setTimeout(trunk.hangUp, SPARE_IDLE_MS);
      });
      return channel;
    }
  }

  /** Runs a script to its end. Throws only when it could not run or did not end in time. */
  run(script: string, options: RunOptions = {}): Promise<Ran> {
    return this.#run(script, options);
  }

  async #run(script: string, options: RunOptions, on?: Trunk): Promise<Ran> {
    const timeoutMs = options.timeoutMs ?? RUN_TIMEOUT_MS;
    const channel = await this.#channel(BOOT, {
      ...(on === undefined ? {} : { on }),
      timeoutMs: Math.min(timeoutMs, RUN_TIMEOUT_MS),
    });
    return new Promise((resolve, reject) => {
      const out: Buffer[] = [];
      const err: Buffer[] = [];
      let size = 0;
      let code: number | null = null;
      const stop = (error: Error): void => {
        clearTimeout(timer);
        channel.close();
        reject(error);
      };
      const timer = setTimeout(() => stop(LATE()), timeoutMs);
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
        if (code === null) return reject(OFFLINE());
        resolve({
          code,
          out: Buffer.concat(out).toString('utf8'),
          err: Buffer.concat(err).toString('utf8').trim(),
        });
      });
      channel.write(scriptBytes(script, options.args));
      void feed(channel, options.input).catch((error: unknown) =>
        stop(error instanceof Error ? error : OFFLINE()),
      );
    });
  }

  /** Runs a script that stays, until it ends or `close` is called. */
  async pipe(script: string, args: readonly string[], sink: PipeSink): Promise<Pipe> {
    const channel = await this.#channel(BOOT);
    let over = false;
    let code: number | null = null;
    channel.on('exit', (status: number | null) => {
      code = status ?? 255;
    });
    channel.on(
      'data',
      afterMark((bytes) => {
        if (!over) sink.data(bytes);
      }),
    );
    channel.stderr.resume();
    channel.on('error', () => undefined);
    channel.on('close', () => {
      this.#leashed.delete(channel);
      if (over) return;
      over = true;
      sink.end(code);
    });
    if (!sink.quiet) this.#leashed.add(channel);
    channel.write(scriptBytes(script, args));
    return {
      send: (line) => void channel.write(`${line}\n`),
      write: (text) => put(channel, text),
      pause: () => void channel.pause(),
      resume: () => void channel.resume(),
      close: () => {
        over = true;
        this.#leashed.delete(channel);
        channel.end();
        channel.close();
      },
    };
  }

  /** A terminal in which `script` runs. */
  async terminal(
    script: string,
    args: readonly string[],
    size: { readonly cols: number; readonly rows: number },
  ): Promise<ClientChannel> {
    return this.#channel(ptyCommand(script, args), { pty: size });
  }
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
