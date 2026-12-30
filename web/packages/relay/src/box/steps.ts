// The setup steps of a box: which are done, which are due, and one after the other through them.
import type { SessionKind, Step, StepId, StepState } from '@web/protocol';
import { problemIn, refuse } from '../problem';
import { syncConfig } from './config';
import { type Login, signIn, startLogin } from './github';
import type { Notes, ProviderSecret } from './port';
import { fields, list, number, parse, text } from './read';
import { INSTALLER, type Outcome, runStep } from './setup';
import type { Line } from './ssh/line';

const IDS: readonly StepId[] = [
  'connect',
  'system',
  'memory',
  'lol',
  'providers',
  'github',
  'workspace',
];
const NOTE = 'setup';
/** lol gets better by the week, and nobody signs in on a server to bring it up to date. */
const LOL_EACH_MS = 24 * 60 * 60_000;
/** A release of lol that is not out yet, or a download that failed. */
const LOL_AGAIN_MS = 30 * 60_000;
const STATES: ReadonlySet<string> = new Set<StepState>(['done', 'skipped', 'failed']);

export interface StepsOptions {
  /** The address of lol's installer. */
  readonly installer?: string;
  readonly lolAgainMs?: number;
  readonly lolEachMs?: number;
}

export interface StepsEnv {
  readonly line: Line;
  readonly notes: Notes;
  readonly options: StepsOptions;
  providers(): readonly ProviderSecret[];
  githubToken(): Promise<string | null>;
  changed(): void;
}

export class Steps {
  readonly #env: StepsEnv;
  #steps = new Map<StepId, Step>();
  #running: Promise<void> | null = null;
  #login: Login | null = null;
  /** When it was last seen to that lol is the newest there. */
  #lolAt = 0;
  /** One at a time: two syncs of the providers must not cross. */
  #syncing: Promise<unknown> = Promise.resolve();

  constructor(env: StepsEnv) {
    this.#env = env;
    this.forget();
    const noted = parse(env.notes.get(NOTE) ?? '');
    this.#lolAt = number(noted?.lolAt);
    for (const kept of list(noted?.steps)) {
      const id = IDS.find((each) => each === fields(kept)?.id);
      const state = text(fields(kept)?.state);
      if (id === undefined || id === 'connect' || state === null || !STATES.has(state)) continue;
      const detail = text(fields(kept)?.detail);
      this.#steps.set(id, {
        id,
        state: state as StepState,
        ...(detail === null ? {} : { detail }),
      });
    }
  }

  list(): readonly Step[] {
    return IDS.map((id) => this.#steps.get(id) ?? { id, state: 'todo' });
  }

  /** Nothing is known of this box. */
  forget(): void {
    this.#steps = new Map(IDS.map((id) => [id, { id, state: 'todo' }]));
  }

  /** All of them are due again. */
  again(): void {
    for (const id of IDS) if (id !== 'connect') this.#steps.set(id, { id, state: 'todo' });
    this.#env.changed();
  }

  /** What failed is due again: somebody asked for a new try, or enough time went by. */
  retry(only?: StepId): void {
    for (const { id, state } of this.list()) {
      if (state === 'failed' && (only ?? id) === id) this.#steps.set(id, { id, state: 'todo' });
    }
  }

  get(id: StepId): Step {
    return this.#steps.get(id) ?? { id, state: 'todo' };
  }

  /** So long until lol is looked at again: when it failed soon, else a day after the last time. */
  lolDueIn(): number {
    const { lolAgainMs = LOL_AGAIN_MS, lolEachMs = LOL_EACH_MS } = this.#env.options;
    if (this.get('lol').state === 'failed') return lolAgainMs;
    return Math.max(0, this.#lolAt + lolEachMs - Date.now());
  }

  /** The setup was never through: it is not a box one can count on yet. */
  fresh(): boolean {
    return this.list().some(({ id, state }) => id !== 'connect' && state === 'todo');
  }

  set(id: StepId, state: StepState, detail?: string): void {
    this.#steps.set(id, { id, state, ...(detail ? { detail } : {}) });
    if (id === 'lol' && state === 'done') this.#lolAt = Date.now();
    if (id !== 'connect') {
      const steps = this.list().filter((step) => STATES.has(step.state));
      this.#env.notes.set(NOTE, JSON.stringify({ steps, lolAt: this.#lolAt }));
    }
    this.#env.changed();
  }

  /** The ones that are due. Throws only when the connection went. */
  async run(): Promise<void> {
    // Asked for while it runs: then once more after it, for what became due in between.
    if (this.#running !== null) await this.#running.catch(() => undefined);
    this.#running ??= this.#run().finally(() => {
      this.#running = null;
    });
    await this.#running;
  }

  async #run(): Promise<void> {
    for (const id of IDS) {
      const state = this.#steps.get(id)?.state;
      // A step that was cut off by a lost connection still says `doing`.
      const isOld = id === 'lol' && state === 'done' && this.lolDueIn() === 0;
      const due = state === 'todo' || state === 'doing' || isOld;
      if (id === 'connect') continue;
      if (id === 'providers') {
        // Always: they may have changed while the box was away.
        await this.providers();
      } else if (id === 'github') {
        // Somebody may have signed another box in since.
        if (due || state === 'skipped') await this.#step(id, () => this.#github());
      } else if (due) {
        await this.#step(id, () =>
          runStep(this.#env.line, id, this.#env.options.installer ?? INSTALLER),
        );
      }
    }
  }

  /** Runs one and keeps what came of it. */
  async #step(id: StepId, work: () => Promise<Outcome>): Promise<void> {
    const before = this.#steps.get(id);
    // Not each time the box connects, only when there is something to wait for.
    if (before?.state !== 'done' && before?.state !== 'skipped') this.set(id, 'doing');
    let outcome: Outcome;
    try {
      outcome = await work();
    } catch (error) {
      const why = problemIn(error);
      if (why === null || why.code === 'offline') throw error;
      outcome = { state: 'failed', detail: why.message };
    }
    this.set(id, outcome.state, outcome.detail);
  }

  providers(): Promise<void> {
    const next = this.#syncing
      .catch(() => undefined)
      .then(() =>
        this.#step('providers', async () => {
          const providers = this.#env.providers();
          const theirs = await syncConfig(this.#env.line, providers);
          if (providers.length === 0) return { state: 'skipped', detail: 'No provider yet' };
          const own = theirs.length === 0 ? '' : `; the server has its own ${theirs.join(', ')}`;
          return { state: 'done', detail: providers.map(({ name }) => name).join(', ') + own };
        }),
      );
    this.#syncing = next;
    return next;
  }

  /** For a session that is about to start: lol is there when it needs it, and knows its providers. */
  async ready(kind: SessionKind): Promise<void> {
    const { state, detail } = this.get('lol');
    // Without the link a session would stand there as starting, and nobody would know why.
    if (kind === 'lol' && state === 'failed') {
      throw refuse('no_lol', detail ?? 'lol could not be installed there.', 'Run the setup again.');
    }
    // It reads them once, when it starts: written there by then, or they could not be.
    await this.#syncing.catch(() => undefined);
  }

  async #github(): Promise<Outcome> {
    const now = await signIn(this.#env.line, null);
    if (now.state !== 'skipped') return now;
    const token = await this.#env.githubToken().catch(() => null);
    return token === null ? now : signIn(this.#env.line, token);
  }

  /** The code to type; the `github` step tells the end. Asked twice it is the same one. */
  async login(signedIn: () => void): Promise<{ readonly url: string; readonly code: string }> {
    if (this.#login === null) {
      const login = await startLogin(this.#env.line);
      this.#login = login;
      this.set('github', 'doing', login.code);
      void login.done
        .then(async (ok) => {
          this.#login = null;
          if (!ok) return this.set('github', 'failed', 'The code was not typed in time');
          await this.#step('github', () => signIn(this.#env.line, null));
          signedIn();
        })
        .catch(() => undefined); // the connection went; the step is still due
    }
    const login = this.#login;
    if (login === null) throw refuse('no_code', 'The sign-in ended just now. Try again.');
    return { url: login.url, code: login.code };
  }
}
