// A scripted server: the `BoxHost` of the fake relay. It answers everything, and nothing is real.
import type {
  Alert,
  Box,
  BoxState,
  Dir,
  Facts,
  Meter,
  Pr,
  Problem,
  Reclaim,
  Step,
  StepId,
  Vitals,
} from '@web/protocol';
import type { BoxEnv, BoxEvents, BoxHost, BoxSpec } from '../src/box/port';
import { refuse } from '../src/problem';
import { scriptedFiles } from './files';
import { HOME, ScriptedSessions, type SessionPlot } from './sessions';

const GB = 1024 ** 3;
const STEPS: readonly StepId[] = [
  'connect',
  'system',
  'memory',
  'lol',
  'providers',
  'github',
  'workspace',
];

export interface BoxPlot {
  /** Where it stands; `null`: it cannot find out. Told once it is connected. */
  readonly country?: string | null;
  readonly cores?: number;
  readonly ram?: number;
  readonly cpu?: number;
  readonly mem?: number;
  /** Percent of the disk that is used. */
  readonly disk?: number;
  readonly state?: BoxState;
  readonly why?: Problem;
  /** Reinstalled: its host key is another one, and once that is accepted it wants a password. */
  readonly reinstalled?: boolean;
  readonly failed?: { readonly step: StepId; readonly detail: string };
  readonly gh?: string | null;
  readonly sudo?: boolean;
  readonly dirs?: readonly string[];
  readonly sessions?: readonly SessionPlot[];
}

const NOT_SIGNED_IN: Step = {
  id: 'github',
  state: 'skipped',
  detail: 'Not signed in to GitHub yet',
};

/** As the real one says it of a server that nobody has said yes to. */
const NEW_HERE: Problem = {
  code: 'host_key_changed',
  message: 'Nobody has said yet that this is your server.',
  fix: 'Compare its host key and say yes on its page.',
  seen: 'SHA256:Zr4XcTgLhB7dEoPsAiKfRjNqVxMe5vYkQ0m3w1uJ2n8',
  keyType: 'ED25519',
  isFirst: true,
};

export const NO_KEY: Problem = {
  code: 'refused',
  message: 'The server does not take your key.',
  fix: 'Add your public key there, or sign in once with a password.',
};

const walk = (value: number, by: number, low: number, high: number): number =>
  Math.min(high, Math.max(low, value + (Math.random() - 0.5) * by));

export class ScriptedBox extends ScriptedSessions implements BoxHost {
  private state: BoxState = 'connecting';
  private why: Problem | undefined;
  private steps: Step[];
  private alerts: Alert[] = [];
  private junk: Reclaim[];
  private reclaimed: readonly Reclaim[] | undefined;
  private lastClean: Box['care']['lastClean'];
  private facts: Facts | undefined;
  private vitals: Vitals | undefined;
  private cpu: number;
  private mem: number;
  private disk: number;
  protected readonly folders: Dir[];
  private pulse: ReturnType<typeof setInterval> | null = null;
  private opened = false;
  /** Added by hand: the password that waits until somebody says yes to the server's key. */
  private password: string | undefined;
  private isKnown = false;
  /** Who `gh` is signed in as there. */
  private gh: string | null;

  constructor(
    private readonly env: BoxEnv,
    events: BoxEvents,
    /** Unset for one that is added by hand: it goes through every step. */
    private readonly plot: BoxPlot | undefined,
    /** What every wait is multiplied with: 1 is real time, 0 is at once. */
    pace = 1,
  ) {
    super(env.spec, events, pace);
    const { cpu = 22, mem = 41, disk = 38 } = plot ?? {};
    this.cpu = cpu;
    this.mem = mem;
    this.disk = disk;
    this.gh = plot === undefined ? null : plot.gh === undefined ? 'octo-dev' : plot.gh;
    this.steps = STEPS.map((id) => {
      if (plot === undefined) return { id, state: 'todo' };
      return id === 'github' && this.gh === null ? NOT_SIGNED_IN : { id, state: 'done' };
    });
    this.junk = [
      { id: 'docker-build', bytes: disk * 0.09 * GB },
      { id: 'docker-images', bytes: disk * 0.05 * GB },
      { id: 'packages', bytes: 1.4 * GB },
      { id: 'journal', bytes: 0.6 * GB },
    ];
    const names = plot?.dirs ?? ['acme/shop', 'acme/docs', 'acme/mobile'];
    this.folders = names.map((name, index) => ({
      path: `${HOME}/workspace/${name}`,
      name,
      branch: index === 0 ? 'feat/refund-reasons' : 'feat/orders',
      usedAt: Date.now() - index * 5 * 3_600_000,
    }));
  }

  private get total(): number {
    return 160 * GB;
  }

  private tell(): void {
    this.events.box(this.box());
  }

  box(): Box {
    const { id, name, host, port, user, order, limit } = this.spec;
    const { country = 'DE' } = this.plot ?? {};
    return {
      id,
      name,
      host,
      port,
      user,
      state: this.state,
      ...(this.why === undefined ? {} : { why: this.why }),
      order,
      limit,
      recent: this.folderList(),
      ...(this.facts === undefined
        ? {}
        : { facts: this.facts, ...(country === null ? {} : { country }) }),
      ...(this.vitals === undefined ? {} : { vitals: this.vitals }),
      setup: this.steps,
      care: {
        alerts: this.alerts,
        ...(this.reclaimed === undefined ? {} : { reclaim: this.reclaimed }),
        ...(this.lastClean === undefined ? {} : { lastClean: this.lastClean }),
      },
    };
  }

  /** What the pages send: `arrive` with something in hand, or as it was when the relay started. */
  open(given: { readonly password?: string; readonly accept?: string } = {}): void {
    const { plot } = this;
    if (plot === undefined) {
      this.password = given.password ?? this.password;
      if (given.accept !== undefined) this.isKnown = given.accept === NEW_HERE.seen;
      this.arrive(this.password);
      return;
    }
    if (this.opened) {
      this.again(plot, given);
      return;
    }
    this.opened = true;
    const { state = 'online', why, failed, sessions = [] } = plot;
    this.state = state;
    this.why = why;
    if (failed !== undefined) this.fail(failed.step, failed.detail);
    if (state !== 'refused') this.learn();
    for (const one of sessions) this.seed(one);
    if (state === 'online') this.beat(false);
  }

  /** The server was there before: it comes back as it was, or with what it was missing. */
  private again(
    plot: BoxPlot,
    { password, accept }: { readonly password?: string; readonly accept?: string },
  ): void {
    const { seen } = this.why ?? {};
    this.why = undefined;
    this.state = 'connecting';
    this.tell();
    this.later(1_500, () => {
      if (password !== undefined && (seen === undefined || seen === accept)) {
        this.state = 'setup';
        this.walkSteps(0);
      } else if (plot.reinstalled && seen !== undefined && seen === accept) {
        this.state = 'refused';
        this.why = NO_KEY;
      } else {
        this.state = plot.state ?? 'online';
        this.why = plot.why;
      }
      this.tell();
      if (this.state === 'online') this.events.signedIn();
    });
  }

  private fail(step: StepId, detail: string): void {
    this.steps = this.steps.map((one) =>
      one.id === step ? { ...one, state: 'failed', detail } : one,
    );
  }

  private learn(): void {
    const { cores = 4, ram = 8, sudo = true } = this.plot ?? {};
    this.facts = {
      hostname: this.spec.name.replaceAll(' ', '-').toLowerCase(),
      os: 'Ubuntu 26.04 LTS',
      arch: 'x86_64',
      cores,
      cpu: { model: 'AMD EPYC-Milan Processor', cores: cores / 2, threads: cores, mhz: 3245 },
      ram: ram * GB,
      disk: this.total,
      bootedAt: Date.now() - 12.5 * 86_400_000,
      sudo,
      docker: true,
      lol: '1.9.0',
      gh: this.gh,
    };
    this.measure();
  }

  /** What the host's name asks for, so that every end of adding one can be seen. */
  private arrive(password?: string): void {
    const { host } = this.spec;
    this.state = 'connecting';
    this.why = undefined;
    this.tell();
    this.later(900, () => {
      if (host.includes('offline')) {
        this.state = 'offline';
        this.why = {
          code: 'offline',
          message: 'The server does not answer.',
          fix: 'Is it on, and is the port right?',
        };
      } else if (!this.isKnown) {
        this.state = 'refused';
        this.why = NEW_HERE;
      } else if (host.includes('refused') && password === undefined) {
        this.state = 'refused';
        this.why = NO_KEY;
      } else {
        this.state = 'setup';
        this.walkSteps(0);
      }
      this.tell();
    });
  }

  private walkSteps(index: number): void {
    const step = STEPS[index];
    if (step === undefined) {
      this.state = 'online';
      this.learn();
      this.beat(false);
      this.tell();
      this.events.signedIn();
      return;
    }
    this.mark({ id: step, state: 'doing' });
    this.later(1_100, async () => {
      if (step === 'github') {
        // As the real one: another server of the member that is signed in lends its sign-in.
        if (this.gh === null && (await this.env.githubToken()) !== null) this.gh = 'octo-dev';
        this.mark(this.gh === null ? NOT_SIGNED_IN : { id: step, state: 'done', detail: this.gh });
      } else {
        const detail = { memory: '4 GB of swap', lol: '1.9.0' }[step as string];
        this.mark({ id: step, state: 'done', ...(detail === undefined ? {} : { detail }) });
      }
      this.walkSteps(index + 1);
    });
  }

  private mark(step: Step): void {
    this.steps = this.steps.map((one) => (one.id === step.id ? step : one));
    this.tell();
  }

  async close(): Promise<void> {
    if (this.pulse !== null) clearInterval(this.pulse);
    this.stopSessions();
  }

  edit(spec: BoxSpec): void {
    this.spec = spec;
    this.queue();
  }

  expect(): void {} // nothing here is far away

  watch(on: boolean): void {
    if (this.state === 'online') this.beat(on);
  }

  private beat(fast: boolean): void {
    if (this.pulse !== null) clearInterval(this.pulse);
    const tick = () => {
      this.measure();
      if (this.vitals !== undefined) this.events.vitals(this.vitals);
    };
    if (fast) tick();
    // why: a scripted server's own heartbeat, no page is behind it
    this.pulse = setInterval(tick, fast ? 2_000 : 30_000);
  }

  private measure(): void {
    const { cores = 4, ram = 8, cpu = 22, mem = 41 } = this.plot ?? {};
    this.cpu = walk(this.cpu, 14, Math.max(1, cpu - 20), Math.min(100, cpu + 25));
    this.mem = walk(this.mem, 3, Math.max(5, mem - 8), Math.min(98, mem + 8));
    const meter = (percent: number, total: number): Meter => ({
      used: Math.round((percent / 100) * total),
      total,
    });
    const load = Number(((this.cpu / 100) * cores).toFixed(2));
    this.vitals = {
      at: Date.now(),
      cpu: Number(this.cpu.toFixed(1)),
      load: [load, Number((load * 0.9).toFixed(2)), Number((load * 0.7).toFixed(2))],
      mem: meter(this.mem, ram * GB),
      swap: meter(6, 4 * GB),
      disk: meter(this.disk, this.total),
      net: { rx: Math.random() * 900_000, tx: Math.random() * 240_000 },
      top: [
        { pid: 4121, name: 'bun', cpu: this.cpu * 0.5, mem: ram * 0.11 * GB },
        { pid: 4088, name: 'lol', cpu: this.cpu * 0.1, mem: 0.06 * GB },
        { pid: 1203, name: 'postgres', cpu: this.cpu * 0.08, mem: ram * 0.07 * GB },
        { pid: 877, name: 'dockerd', cpu: this.cpu * 0.05, mem: ram * 0.02 * GB },
      ],
    };
    const level = this.disk >= 90 ? 'bad' : this.disk >= 80 ? 'warn' : null;
    const before = this.alerts.find((alert) => alert.kind === 'disk');
    if (before?.level === (level ?? undefined)) return;
    this.alerts =
      level === null ? [] : [{ kind: 'disk', level, value: Math.round(this.disk), at: Date.now() }];
    if (level !== null) this.reclaimed = this.junk;
    this.tell();
  }

  setup(): void {
    this.state = 'setup';
    this.steps = STEPS.map((id) => ({ id, state: 'todo' }));
    this.walkSteps(0);
  }

  syncProviders(): void {}

  async trust(): Promise<void> {
    await this.takes(300);
  }

  async prove(): Promise<void> {}

  async distrust(): Promise<void> {}
  forgetOldKey(): void {}

  async githubToken(): Promise<string | null> {
    return this.state === 'online' && this.gh !== null ? 'gho_scripted' : null;
  }

  protected get hostname(): string {
    return this.facts?.hostname ?? 'box';
  }

  protected ready(): void {
    if (this.state === 'online' || this.state === 'setup') return;
    throw refuse('offline', `${this.spec.name} is not connected.`, 'Try again when it is back.');
  }

  async dirs(): Promise<readonly Dir[]> {
    this.ready();
    await this.takes(250);
    return [...this.folders].sort((a, b) => b.usedAt - a.usedAt);
  }

  readonly files = scriptedFiles(
    () => this.ready(),
    HOME,
    this.pace === 0 ? undefined : (millis, act) => this.later(millis, act),
  );

  async pr(dir: string, branch: string): Promise<Pr | null> {
    this.ready();
    await this.takes(600);
    return this.files.pr(dir, branch);
  }

  async clone(repo: string): Promise<Dir> {
    this.ready();
    await this.takes(2_000);
    if (repo.startsWith('nobody/')) {
      throw refuse(
        'clone_failed',
        `There is no ${repo}, or this server may not see it.`,
        'Sign in to GitHub on this server.',
      );
    }
    const dir = {
      path: `${HOME}/workspace/${repo}`,
      name: repo,
      branch: 'main',
      usedAt: Date.now(),
    };
    this.folders.push(dir);
    return dir;
  }

  async reclaim(): Promise<readonly Reclaim[]> {
    this.ready();
    await this.takes(700);
    this.reclaimed = this.junk;
    this.tell();
    return this.junk;
  }

  async clean(ids: readonly string[]): Promise<{ readonly freed: number }> {
    this.ready();
    await this.takes(1_800);
    const gone = this.junk.filter((one) => ids.includes(one.id));
    const freed = gone.reduce((sum, one) => sum + one.bytes, 0);
    this.junk = this.junk.filter((one) => !ids.includes(one.id));
    this.reclaimed = this.junk;
    this.lastClean = { at: Date.now(), freed, auto: false };
    this.disk = Math.max(5, this.disk - (freed / this.total) * 100);
    this.measure();
    this.tell();
    return { freed };
  }

  /** The step waits with the code until it is approved, and ends by itself after a while. */
  async github(): Promise<{ readonly url: string; readonly code: string }> {
    this.ready();
    const code = 'WDJB-MJHT';
    const asked = this.steps.some(({ id, state }) => id === 'github' && state === 'doing');
    if (!asked) {
      this.mark({ id: 'github', state: 'doing', detail: code });
      this.later(8_000, () => {
        this.gh = 'octo-dev';
        if (this.facts !== undefined) this.facts = { ...this.facts, gh: this.gh };
        this.mark({ id: 'github', state: 'done', detail: this.gh });
      });
    }
    return { url: 'https://github.com/login/device', code };
  }
}
