// Looks after a box for somebody who mostly does not: says when disk, memory or load get tight, and
// frees what is made again by itself before the disk is full.
import type { Alert, Care, Reclaim, Vitals } from '@web/protocol';
import { refuse } from '../problem';
import type { Notes } from './port';
import { fields, list, number, parse, text } from './read';
import careScript from './scripts/care.sh' with { type: 'text' };
import common from './scripts/common.sh' with { type: 'text' };
import type { Line } from './ssh/line';

const script = common + careScript;

/** All there are. An id comes only when there is something to free. */
export const RECLAIM_IDS = [
  'docker-build',
  'docker-images',
  'packages',
  'builds',
  'browsers',
  'journal',
  'crashes',
] as const;

/**
 * What goes by itself on a full disk: only what the next build or install makes again without
 * anybody noticing. Logs and crash dumps are not made again, and an old browser of Playwright only
 * when somebody installs it: those are offered, and a person says yes.
 */
const AUTO_IDS: readonly (typeof RECLAIM_IDS)[number][] = [
  'docker-build',
  'docker-images',
  'packages',
  'builds',
];

/**
 * Off: nothing is deleted on a server unless a person asked for it; over 90 % it is only offered.
 * It was tried on one full server, an Ubuntu 24.04 in a virtual machine with docker 29, pnpm, uv and
 * apt: named volumes, stopped containers, images of `docker commit` and `docker import`, and a repo
 * with uncommitted work were the same afterwards. Not tried: an older docker, which keeps the images
 * a build has replaced, and ccache, Go and cargo in use.
 */
const AUTO_CLEAN = false;

type Level = Alert['level'];
type Measured = 'disk' | 'memory' | 'load';

/** Where each begins, and where it is over again: a value that swings around one line is one alert. */
const LINES: Readonly<
  Record<Measured, Readonly<Record<Level, readonly [on: number, off: number]>>>
> = {
  disk: { warn: [80, 77], bad: [90, 87] },
  memory: { warn: [90, 85], bad: [96, 92] },
  // Per core, over five minutes.
  load: { warn: [2, 1.5], bad: [4, 3] },
};
/** A test run may eat the memory for a moment: only what stays is told. */
const MEMORY_STAYS_MS = 60_000;
/** How long a kill is told: of a server that was full, and of one program at a ceiling of its own. */
const OOM_SHOWN_MS: Readonly<Record<Level, number>> = { bad: 6 * 60 * 60_000, warn: 30 * 60_000 };

/** Docker's list of its build cache can have thousands of entries. */
const MAX_MEASURED = 4 * 1024 * 1024;

const AUTO_AT = 90;
const HOUR = 60 * 60_000;
const MEASURE_EACH = 6 * HOUR;
const WEEK = 7 * 24 * HOUR;

const percent = ({ used, total }: { used: number; total: number }): number =>
  total > 0 ? (100 * used) / total : 0;

const levelOf = (kind: Measured, value: number, before: Level | null): Level | null => {
  const { warn, bad } = LINES[kind];
  if (value >= bad[0] || (before === 'bad' && value >= bad[1])) return 'bad';
  if (value >= warn[0] || (before !== null && value >= warn[1])) return 'warn';
  return null;
};

/** The build cache of docker nobody used for a week, from its API's answer. */
export const oldBuildCache = (answer: string, now: number): number => {
  let bytes = 0;
  for (const each of list(parse(answer)?.BuildCache)) {
    const entry = fields(each);
    // What an image shares with the cache stays with the image.
    if (entry === null || entry.InUse === true || entry.Shared === true) continue;
    const used = Date.parse(text(entry.LastUsedAt) ?? text(entry.CreatedAt) ?? '');
    if (now - used > WEEK) bytes += number(entry.Size);
  }
  return bytes;
};

/** Biggest first. */
const readReclaim = (out: string, now: number): readonly Reclaim[] => {
  const found = new Map<string, number>();
  for (const line of out.split('\n')) {
    if (line.startsWith('@cache ')) {
      const bytes = oldBuildCache(line.slice('@cache '.length), now);
      if (bytes > 1024 * 1024) found.set('docker-build', bytes);
      continue;
    }
    const [id = '', bytes = ''] = line.split(' ');
    if (RECLAIM_IDS.some((known) => known === id)) found.set(id, Number(bytes));
  }
  return [...found].map(([id, bytes]) => ({ id, bytes })).toSorted((a, b) => b.bytes - a.bytes);
};

export interface KeeperEnv {
  readonly line: Pick<Line, 'run'>;
  readonly notes: Notes;
  cores(): number;
  /** `care()` is another one now. */
  changed(): void;
  /** The disk is another one now. */
  cleaned(): void;
  now?(): number;
  /** Instead of `AUTO_CLEAN`. */
  readonly auto?: boolean;
}

export class Keeper {
  readonly #env: KeeperEnv;
  #alerts: readonly Alert[] = [];
  #reclaim: readonly Reclaim[] | undefined;
  #lastClean: Care['lastClean'];
  #memorySince: number | null = null;
  #measuredAt = Number.NEGATIVE_INFINITY;
  #autoAt = Number.NEGATIVE_INFINITY;
  #busy: Promise<unknown> | null = null;

  constructor(env: KeeperEnv) {
    this.#env = env;
    const kept = parse(env.notes.get('clean') ?? '');
    if (kept !== null) {
      this.#lastClean = {
        at: number(kept.at),
        freed: number(kept.freed),
        auto: kept.auto === true,
      };
    }
  }

  #now(): number {
    return this.#env.now?.() ?? Date.now();
  }

  care(): Care {
    return {
      alerts: this.#alerts,
      ...(this.#reclaim === undefined ? {} : { reclaim: this.#reclaim }),
      ...(this.#lastClean === undefined ? {} : { lastClean: this.#lastClean }),
    };
  }

  /**
   * The kernel killed `name` for its memory; `capped`: only that program was at its ceiling, `null`
   * when nobody can tell. That is no reason to say that the server was full.
   */
  oom(name: string, capped: boolean | null): void {
    const at = this.#now();
    const level = capped === false ? 'bad' : 'warn';
    const before = this.#alerts.find((alert) => alert.kind === 'oom');
    // A server that was full is the worse news, and stays.
    if (level === 'warn' && before?.level === 'bad') return;
    this.#set([
      ...this.#alerts.filter((alert) => alert !== before),
      { kind: 'oom', level, value: name, at },
    ]);
  }

  /** `up`: seconds since the server was started. */
  hear(vitals: Omit<Vitals, 'at'>, up: number): void {
    const now = this.#now();
    const booted = now - up * 1000;
    const disk = percent(vitals.disk);
    const memory = percent(vitals.mem);
    if (memory < LINES.memory.warn[0]) this.#memorySince = null;
    else this.#memorySince ??= now;
    const stays = this.#memorySince !== null && now - this.#memorySince >= MEMORY_STAYS_MS;
    const known = this.#alerts.some((alert) => alert.kind === 'memory');

    const next = [
      this.#alert('disk', Math.round(disk), now),
      ...(stays || known ? [this.#alert('memory', Math.round(memory), now)] : []),
      this.#alert('load', Math.round((vitals.load[1] / this.#env.cores()) * 10) / 10, now),
      // What was killed before the server was started again is over.
      this.#alerts.find(
        ({ kind, level, at }) => kind === 'oom' && at >= booted && now - at < OOM_SHOWN_MS[level],
      ),
    ];
    this.#set(next.filter((alert) => alert !== undefined));
    this.#keep(disk, now);
  }

  #alert(kind: Measured, value: number, now: number): Alert | undefined {
    const before = this.#alerts.find((alert) => alert.kind === kind);
    const level = levelOf(kind, value, before?.level ?? null);
    if (level === null) return undefined;
    // Since when: that of a level stays while the level does.
    return { kind, level, value, at: before?.level === level ? before.at : now };
  }

  #set(next: readonly Alert[]): void {
    const same = JSON.stringify(next) === JSON.stringify(this.#alerts);
    this.#alerts = next;
    if (!same) this.#env.changed();
  }

  /** Over 80 % it finds out what could go; over 90 % that goes by itself, where it may. */
  #keep(disk: number, now: number): void {
    if (this.#busy !== null) return;
    const auto = this.#env.auto ?? AUTO_CLEAN;
    if (auto && disk >= AUTO_AT && now - this.#autoAt >= HOUR) {
      this.#autoAt = now;
      this.#quietly(this.#clean(AUTO_IDS, true));
    } else if (disk >= LINES.disk.warn[0] && now - this.#measuredAt >= MEASURE_EACH) {
      this.#quietly(this.measure());
    }
  }

  /** In the background: when the box is gone in between, the next reading starts it again. */
  #quietly(work: Promise<unknown>): void {
    this.#busy = work
      .catch(() => undefined)
      .finally(() => {
        this.#busy = null;
      });
  }

  async measure(): Promise<readonly Reclaim[]> {
    this.#measuredAt = this.#now();
    const ran = await this.#env.line.run(script, {
      args: ['measure'],
      timeoutMs: 5 * 60_000,
      max: MAX_MEASURED,
    });
    if (ran.code !== 0) throw refuse('box_failed', ran.err || 'It could not be measured.');
    const reclaim = readReclaim(ran.out, this.#now());
    const same = JSON.stringify(reclaim) === JSON.stringify(this.#reclaim);
    this.#reclaim = reclaim;
    if (!same) this.#env.changed();
    return reclaim;
  }

  async clean(ids: readonly string[]): Promise<{ readonly freed: number }> {
    const known = RECLAIM_IDS.filter((id) => ids.includes(id));
    if (known.length === 0) throw refuse('invalid', 'There is nothing of this kind to free.');
    return { freed: await this.#clean(known, false) };
  }

  async #clean(ids: readonly string[], auto: boolean): Promise<number> {
    const ran = await this.#env.line.run(script, {
      args: ['clean', auto ? 'auto' : 'asked', ...ids],
      timeoutMs: 20 * 60_000,
    });
    if (ran.code === 8) return 0; // another relay has just done it
    if (ran.code !== 0) throw refuse('box_failed', ran.err || 'Nothing could be freed.');
    const freed = Number(ran.out.trim()) || 0;
    this.#lastClean = { at: this.#now(), freed, auto };
    this.#env.notes.set('clean', JSON.stringify(this.#lastClean));
    this.#env.cleaned();
    this.#env.changed();
    await this.measure();
    return freed;
  }
}
