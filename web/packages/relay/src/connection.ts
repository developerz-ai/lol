// One WebSocket from its first frame on: `hello`, then requests, each answered once.
import {
  type Call,
  type Input,
  type KeptKeys,
  type Millis,
  PROTOCOL,
  type Problem,
  readTermFrame,
  type Snapshot,
} from '@web/protocol';
import type { Ssh } from './box/port';
import type { Brake } from './brake';
import { calls } from './calls';
import type { Member } from './member';
import { Page, type Wire } from './page';
import { problemIn, refuse } from './problem';
import { isCall, readInput } from './requests';
import type { Identity, Verifier } from './token';

export interface ConnectionParts {
  readonly ssh: Ssh;
  readonly verifier: Verifier;
  readonly brake: Brake;
  readonly password: string;
  readonly now: () => Millis;
  readonly log: (line: string, thrown?: unknown) => void;
  readonly info: Snapshot['relay'];
  member(uid: string): Member | undefined;
  join(identity: Identity): Promise<Member>;
  rename(member: Member, identity: Identity): void;
  /** All their pages but the one that asks are closed at once. */
  leave(member: Member, page: Page): Promise<readonly KeptKeys[]>;
  /** Somebody at this address sends what no page does. */
  noise(address: string): void;
}

/** Closed for its sign-in: the page takes a new token before it comes back. */
export const CLOSE_TOKEN = 4401;
export const CLOSE_LEFT = 4403;
const CLOSE_NOISE = 4400;
const CLOSE_FAULT = 1011;
const HELLO_WITHIN = 10_000;
/** Before `hello` a frame is read for nobody; the tokens in one are not a tenth of this. */
const HELLO_LENGTH = 32 * 1024;
/** How long a token may be over before its socket goes. */
const GRACE = 2 * 60_000;
const MOST_AT_ONCE = 64;

const samePassword = (given: string, right: string): boolean => {
  const digest = (text: string) => new Bun.CryptoHasher('sha256').update(text).digest();
  return crypto.timingSafeEqual(digest(given), digest(right));
};

export class Connection {
  private page: Page | null = null;
  private member: Member | null = null;
  private greeted = false;
  private pending = 0;
  private readonly since: Millis;

  constructor(
    private readonly wire: Wire,
    readonly address: string,
    private readonly parts: ConnectionParts,
  ) {
    this.since = parts.now();
  }

  /** Nobody knows yet whose it is, or nobody's any more. */
  get stranger(): boolean {
    return this.page === null;
  }

  /** Never rejects: in the socket's handler that would end the process, and everybody's page. */
  async message(data: string | Uint8Array): Promise<void> {
    try {
      if (this.ended) return;
      if (this.page === null) await this.first(data);
      else if (this.member?.sent.take(data.length) === false) {
        this.parts.log(`${this.member.me.login} sent too much at once: the page was closed`);
        this.close(CLOSE_NOISE, 'too much at once');
      } else if (typeof data === 'string') await this.request(data);
      else {
        const frame = readTermFrame(data);
        // A key typed while the terminal ended: there is nobody left to read it.
        if (frame !== null) this.page.terms.get(frame.term)?.terminal.write(frame.data);
      }
    } catch (thrown) {
      this.parts.log('a frame failed', thrown);
      this.close(CLOSE_FAULT, 'the relay failed at this');
    }
  }

  /** One frame, a small one, and it is `hello`: until then a socket costs next to nothing. */
  private async first(data: string | Uint8Array): Promise<void> {
    if (this.greeted || typeof data !== 'string' || data.length > HELLO_LENGTH) {
      this.noise('the first frame is hello');
      return;
    }
    this.greeted = true;
    await this.request(data);
  }

  private noise(reason: string): void {
    if (this.page === null) this.parts.noise(this.address);
    this.close(CLOSE_NOISE, reason);
  }

  private async request(data: string): Promise<void> {
    let frame: { readonly id?: unknown; readonly t?: unknown } | null = null;
    try {
      frame = JSON.parse(data);
    } catch {
      // Not JSON: closed below with every other frame that cannot be answered.
    }
    const id = frame?.id;
    if (typeof id !== 'number' || !Number.isSafeInteger(id)) {
      this.noise('a frame that is no request');
      return;
    }
    const t = frame?.t;
    const after: (() => void)[] = [];
    const answer = (body: { ok: true; out: unknown } | { ok: false; error: Problem }) => {
      // A list of megabytes is not written out for a socket that is gone.
      if (this.ended) return;
      if (this.page === null) this.wire.send(JSON.stringify({ re: id, ...body }), false);
      else this.page.answer({ re: id, ...body });
    };
    if (this.pending >= MOST_AT_ONCE) {
      answer({ ok: false, error: { code: 'too_many', message: 'Too many requests at once.' } });
      return;
    }
    this.pending += 1;
    try {
      const out = await this.run(t, frame, (act) => after.push(act));
      answer({ ok: true, out });
      for (const act of after) act();
    } catch (thrown) {
      const problem = problemIn(thrown);
      if (problem === null) this.parts.log(`${String(t)} failed`, thrown);
      answer({
        ok: false,
        error: problem ?? { code: 'internal', message: 'The relay failed at this. Try again.' },
      });
      if (problem?.code === 'bad_token') this.close(CLOSE_TOKEN, 'token');
      else if (this.page === null) this.close(CLOSE_NOISE, 'hello was refused');
    } finally {
      this.pending -= 1;
    }
  }

  private async run(t: unknown, frame: unknown, after: (act: () => void) => void) {
    if (!isCall(t)) {
      throw refuse(
        'invalid',
        'The relay does not know this request.',
        'It may be older than the page: run its install line again, it updates in place.',
      );
    }
    if (t === 'hello') return this.hello(readInput('hello', frame));
    const { member, page } = this;
    if (member === null || page === null) throw refuse('bad_token', 'The first frame is hello.');
    return this.call(t, { member, page }, frame, after);
  }

  private call<C extends Exclude<Call, 'hello'>>(
    call: C,
    { member, page }: { member: Member; page: Page },
    frame: unknown,
    after: (act: () => void) => void,
  ) {
    const place = {
      member,
      page,
      ssh: this.parts.ssh,
      after,
      renew: (token: string) => this.renew(token),
      leave: async () => {
        const kept = await this.parts.leave(member, page);
        after(() => page.close(CLOSE_LEFT, 'left'));
        return kept;
      },
    };
    return calls[call](place, readInput(call, frame));
  }

  private async hello(input: Input<'hello'>): Promise<Snapshot> {
    if (this.page !== null) throw refuse('invalid', 'hello was said already.');
    if (input.protocol < PROTOCOL) {
      throw refuse('old_page', 'This page is older than the relay.', 'Reload the page.');
    }
    if (input.protocol > PROTOCOL) {
      throw refuse(
        'old_relay',
        'This relay is older than the page.',
        'Run its install line again: it updates in place.',
      );
    }
    const identity = await this.parts.verifier.verify(input.token);
    const known = this.parts.member(identity.me.uid);
    const member = known ?? (await this.join(identity, input.password));
    this.parts.rename(member, identity);
    if (input.notify !== undefined) member.store.setNotifyToken(input.notify);
    const page = new Page(this.wire, identity.until, this.since);
    // Closed while it was asked: nothing may stay behind for it.
    if (this.ended) throw refuse('bad_token', 'The page is gone.');
    member.connect(page);
    this.member = member;
    this.page = page;
    void member.providers
      .refresh()
      .catch((thrown) => this.parts.log('the providers could not be checked', thrown));
    return member.snapshot(this.parts.info);
  }

  private async join(identity: Identity, password: string | undefined): Promise<Member> {
    if (password === undefined) {
      throw refuse(
        'not_member',
        'You have not joined this relay yet.',
        'Enter its password, or open its join link.',
      );
    }
    const { brake } = this.parts;
    const who = [`address:${this.address}`, `user:${identity.me.uid}`];
    const wait = brake.wait(who);
    if (wait > 0) {
      throw refuse(
        'bad_password',
        'Too many wrong passwords.',
        `Try again in ${Math.ceil(wait / 1000)} s.`,
      );
    }
    if (!samePassword(password, this.parts.password)) {
      brake.wrong(who);
      throw refuse(
        'bad_password',
        'This is not the password of the relay.',
        'Whoever runs the relay finds it at the end of its join link.',
      );
    }
    return this.parts.join(identity);
  }

  private async renew(token: string): Promise<void> {
    const identity = await this.parts.verifier.verify(token);
    if (identity.me.uid !== this.member?.me.uid) {
      throw refuse('bad_token', 'This sign-in is of somebody else.', 'Reload the page.');
    }
    if (this.page !== null) this.page.until = identity.until;
  }

  private ended = false;

  /** Nobody said hello, or the sign-in ran out and no new one came. */
  sweep(): void {
    const now = this.parts.now();
    const late =
      this.page === null ? now - this.since > HELLO_WITHIN : now > this.page.until + GRACE;
    if (late) this.close(CLOSE_TOKEN, 'token');
  }

  drained(): void {
    this.page?.drained();
  }

  close(code: number, reason: string): void {
    this.wire.close(code, reason);
    this.closed();
  }

  /** The socket is gone, from whichever end; `code` when it was not ours that closed it. */
  closed(code?: number): void {
    this.ended = true;
    if (this.page !== null) this.member?.disconnect(this.page, code);
    this.page = null;
    this.member = null;
  }
}
