// One SSH connection to a box, and the channels on it.
import type { Client, ClientChannel } from 'ssh2';
import { refuse } from '../../problem';
import { BOOT } from './command';
import type { Opened } from './connect';

/** sshd's `MaxSessions` is 10; a little room for the user's own settings. */
const CHANNELS = 8;
const SPARE_IDLE_MS = 30_000;
/** For the server to open a channel. */
export const OPEN_WITHIN_MS = 30_000;

export const LATE = () => refuse('timeout', 'The server took too long to answer.');
export const OFFLINE = () => refuse('offline', 'The server is not connected right now.');

/** What `work` gives, for as long as somebody has time for it: it goes on without them. */
export const within = <T>(ms: number, work: Promise<T>): Promise<T> => {
  let timer: ReturnType<typeof setTimeout> | undefined;
  const late = new Promise<never>((_, reject) => {
    timer = setTimeout(() => reject(LATE()), ms);
  });
  return Promise.race([work, late]).finally(() => clearTimeout(timer));
};

export interface Pty {
  readonly cols: number;
  readonly rows: number;
}

export interface ChannelOptions {
  readonly pty?: Pty;
  readonly timeoutMs?: number;
}

export class Trunk {
  readonly hangUp: () => void;
  readonly #client: Client;
  readonly #spare: boolean;
  #used = 0;
  #room = CHANNELS;
  #closed = false;
  #idle: ReturnType<typeof setTimeout> | undefined;
  /** Whether a channel is kept open for the next script, and the one that is. */
  #keepsOne = false;
  #opening: Promise<void> | null = null;
  #ahead: ClientChannel | null = null;

  /** `spare`: it goes when nothing was open on it for a while. */
  constructor({ client, hangUp }: Opened, spare: boolean) {
    this.#client = client;
    this.#spare = spare;
    this.hangUp = () => {
      clearTimeout(this.#idle);
      hangUp();
    };
    client.on('error', () => undefined); // 'close' follows and is what counts
    client.on('close', () => {
      this.#closed = true;
      clearTimeout(this.#idle);
    });
    this.#rest(); // whoever it was made for may have found room elsewhere
  }

  onClose(act: () => void): void {
    this.#client.on('close', act);
  }

  hasRoom(command: string): boolean {
    if (this.#used < this.#room) return true;
    return command === BOOT && (this.#ahead !== null || this.#opening !== null);
  }

  /**
   * To open a channel and to start a shell on it is two ways to the server and back. While somebody
   * is there that is done ahead: what they press next has only its own way to go.
   */
  keepOneAhead(on: boolean): void {
    this.#keepsOne = on;
    this.#prepare();
    if (on) return;
    this.#ahead?.close();
    this.#ahead = null;
  }

  #prepare(): void {
    if (!this.#keepsOne || this.#opening !== null || this.#ahead !== null) return;
    if (this.#used >= this.#room || this.#closed) return;
    this.#opening = this.#open(BOOT, {})
      .then((channel) => {
        if (channel === null) return;
        if (!this.#keepsOne) return channel.close();
        this.#ahead = channel;
        channel.on('close', () => {
          if (this.#ahead === channel) this.#ahead = null;
        });
      })
      .catch(() => undefined) // whoever asks for one hears why
      .finally(() => {
        this.#opening = null;
      });
  }

  /** A channel for `command`; `null` when the server opens no more on this connection. */
  async channel(command: string, options: ChannelOptions): Promise<ClientChannel | null> {
    const { timeoutMs = OPEN_WITHIN_MS } = options;
    const until = performance.now() + timeoutMs;
    // The one that is on its way has the last place.
    if (command === BOOT && this.#used >= this.#room && this.#opening !== null) {
      await within(timeoutMs, this.#opening);
    }
    const ahead = command === BOOT ? this.#ahead : null;
    if (ahead !== null) this.#ahead = null;
    const left = until - performance.now();
    const channel = ahead ?? (await this.#open(command, { ...options, timeoutMs: left }));
    this.#prepare();
    return channel;
  }

  async #open(
    command: string,
    { pty, timeoutMs = OPEN_WITHIN_MS }: ChannelOptions,
  ): Promise<ClientChannel | null> {
    this.#used += 1;
    clearTimeout(this.#idle);
    const channel = await this.#exec(command, pty, timeoutMs);
    // Its place stays taken: the server may still open it.
    if (channel === 'late') throw LATE();
    if (channel === 'lost') {
      this.#used -= 1;
      throw OFFLINE();
    }
    if (channel === 'full') {
      // This server allows fewer than ten: no more than are open now, from here on.
      this.#used -= 1;
      if (this.#used === 0) {
        throw refuse(
          'no_channel',
          'The server lets nobody run a command over SSH.',
          'Look for ForceCommand, MaxSessions or a restricted key in its sshd settings.',
        );
      }
      this.#room = this.#used;
      return null;
    }
    channel.on('close', () => this.#free());
    return channel;
  }

  #free(): void {
    this.#used -= 1;
    this.#prepare();
    this.#rest();
  }

  #rest(): void {
    if (this.#used > 0 || !this.#spare || this.#closed) return;
    this.#idle = setTimeout(this.hangUp, SPARE_IDLE_MS);
  }

  #exec(command: string, pty: Pty | undefined, timeoutMs: number) {
    return new Promise<ClientChannel | 'full' | 'lost' | 'late'>((resolve) => {
      let late = false;
      const timer = setTimeout(() => {
        late = true;
        resolve('late');
      }, timeoutMs);
      const options = pty === undefined ? {} : { pty: { term: 'xterm-256color', ...pty } };
      try {
        this.#client.exec(command, options, (error, opened) => {
          clearTimeout(timer);
          if (!late) return resolve(error ? ('reason' in error ? 'full' : 'lost') : opened);
          // Nobody waits for it any more.
          if (error) return this.#free();
          opened.on('close', () => this.#free());
          opened.close();
        });
      } catch {
        clearTimeout(timer);
        resolve('lost'); // ssh2 throws for a socket that has just closed
      }
    });
  }
}
