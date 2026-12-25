// The providers of one member: checked, stored, and told to the pages and the boxes.
import type { Input, Millis, Output, Problem, Provider, Push } from '@web/protocol';
import { problemIn, refuse } from '../problem';
import type { MemberStore, StoredProvider } from '../store/member-store';
import { type Turns, turns } from '../turns';
import { checkName, isOpenRouter, nameFor, readAddress, written } from './address';
import { asProblem, listModels, type Model } from './models';
import { type SignInParts, signIn } from './sign-in';

export interface ProviderDeskParts extends SignInParts {
  readonly store: MemberStore;
  readonly push: (key: string, push: Push) => void;
  /** The list or a key changed: the boxes write it down. */
  readonly changed: () => void;
  readonly log: (line: string, thrown?: unknown) => void;
}

interface Checked {
  readonly at: Millis;
  readonly models: readonly Model[] | null;
  readonly why?: Problem;
}

const FRESH = 60 * 60_000;
const MOST = 50;
const MOST_SIGN_INS = 5;
/** Lists read at once for one member: each may be megabytes, and they come in all at once. */
const LISTS = 2;
/** Models kept for one member, of all providers together. */
const MOST_MODELS = 10_000;

export class ProviderDesk {
  private readonly checks = new Map<string, Checked>();
  /** By origin: a second sign-in there takes the first one's place. */
  private readonly signIns = new Map<string, AbortController>();

  private readonly turn: Turns = turns(LISTS);
  private refreshing: Promise<void> | null = null;
  /** What `models` answers: megabytes at worst, so all pages get the same one. */
  private all: Output<'provider.models'> | null = null;
  private closed = false;

  constructor(private readonly parts: ProviderDeskParts) {}

  private shown(stored: StoredProvider): Provider {
    const { name, url, key, sort, models, addedAt } = stored;
    const why = this.checks.get(name)?.why;
    return {
      name,
      url,
      key: key === null ? null : key.slice(-4),
      sort,
      models,
      ...(why === undefined ? {} : { why }),
      addedAt,
    };
  }

  list(): readonly Provider[] {
    return this.parts.store.providers().map((provider) => this.shown(provider));
  }

  private checkRoom(name: string): void {
    const all = this.parts.store.providers();
    if (all.length >= MOST && !all.some((provider) => provider.name === name)) {
      throw refuse('too_many', `At most ${MOST} providers.`);
    }
  }

  private async listOf(url: URL, key: string | null, now?: 'first') {
    const gone = () => refuse('not_member', 'You have left this relay.');
    const models = await this.turn(async () => {
      if (this.closed) throw gone();
      return listModels(this.parts, url, key);
    }, now);
    if (this.closed) throw gone();
    return models;
  }

  async set(input: Input<'provider.set'>): Promise<Provider> {
    const { store } = this.parts;
    const url = readAddress(input.url);
    const all = store.providers();
    const old = all.find((provider) => provider.name === input.name);
    const others = all.filter((provider) => provider !== old).map((provider) => provider.name);
    checkName(input.name, others);
    this.checkRoom(input.name);
    // A key goes to the host it was entered for: another address needs it entered again.
    const sameHost = old !== undefined && new URL(old.url).origin === url.origin;
    const key = input.key === undefined ? (sameHost ? old.key : null) : input.key.trim() || null;
    if (key !== null && !/^[!-~]+$/.test(key)) {
      throw refuse('invalid', 'A key has no spaces and no special characters.');
    }
    if (key !== null && /^[$!]/.test(key)) {
      // In lol's config such a key is a variable, or a command that lol runs.
      throw refuse('invalid', 'A key does not start with $ or !.');
    }
    const models = await this.listOf(url, key, 'first');
    this.checkRoom(input.name); // others may have come while it was asked
    return this.save({
      name: input.name,
      url: written(url),
      key,
      sort: isOpenRouter(url) ? (input.sort ?? old?.sort ?? null) : null,
      models,
      addedAt: old?.addedAt ?? this.parts.now(),
    });
  }

  private save(
    provider: Omit<StoredProvider, 'models'> & { readonly models: readonly Model[] | null },
  ): Provider {
    const stored = { ...provider, models: provider.models?.length ?? null };
    this.parts.store.saveProvider(stored);
    this.keep(provider.name, { at: this.parts.now(), models: provider.models });
    const shown = this.shown(stored);
    this.parts.push(`provider:${provider.name}`, { t: 'provider', provider: shown });
    this.parts.changed();
    return shown;
  }

  /** As many of its models as there is room for beside the others'. */
  private keep(name: string, checked: Checked): void {
    let room = MOST_MODELS;
    for (const [other, { models }] of this.checks) if (other !== name) room -= models?.length ?? 0;
    const models = checked.models?.slice(0, Math.max(0, room)) ?? null;
    this.checks.set(name, { ...checked, models });
    this.all = null;
  }

  remove(name: string): void {
    if (!this.parts.store.removeProvider(name)) {
      throw refuse('not_found', `There is no provider ${name}.`);
    }
    this.checks.delete(name);
    this.all = null;
    this.parts.push(`provider:${name}`, { t: 'provider.gone', name });
    this.parts.changed();
  }

  /** Asks again what was not asked for an hour; a page hears of it when something is different. */
  refresh(): Promise<void> {
    // Every page asks for this: those that come while it runs wait for the same answers.
    this.refreshing ??= this.checkDue().finally(() => {
      this.refreshing = null;
    });
    return this.refreshing;
  }

  private async checkDue(): Promise<void> {
    const due = this.parts.store
      .providers()
      .filter(({ name }) => this.parts.now() - (this.checks.get(name)?.at ?? 0) >= FRESH);
    await Promise.all(due.map((provider) => this.check(provider))); // why: at most MOST rows
  }

  private async check(provider: StoredProvider): Promise<void> {
    const { store, now, push } = this.parts;
    const before = this.checks.get(provider.name);
    let next: Checked;
    try {
      next = { at: now(), models: await this.listOf(new URL(provider.url), provider.key) };
    } catch (thrown) {
      next = { at: now(), models: before?.models ?? null, why: asProblem(thrown) };
    }
    if (this.closed) return;
    const current = store.providers().find(({ name }) => name === provider.name);
    // Removed or changed while it was asked: this answer is about the old one.
    if (current === undefined || current.url !== provider.url || current.key !== provider.key)
      return;
    this.keep(provider.name, next);
    const models = next.why === undefined ? (next.models?.length ?? null) : current.models;
    if (models === current.models && next.why?.code === before?.why?.code) return;
    const stored = { ...current, models };
    store.saveProvider(stored);
    push(`provider:${provider.name}`, { t: 'provider', provider: this.shown(stored) });
  }

  async models(): Promise<Output<'provider.models'>> {
    await this.refresh();
    this.all ??= this.parts.store.providers().flatMap(({ name }) =>
      (this.checks.get(name)?.models ?? []).map((model) => ({
        ref: `${name}/${model.id}`,
        name: model.name,
      })),
    );
    return this.all;
  }

  async connect(input: Input<'provider.connect'>): Promise<Output<'provider.connect'>> {
    const url = readAddress(input.url);
    const all = this.parts.store.providers();
    const known = all.find((provider) =>
      input.name === undefined
        ? new URL(provider.url).origin === url.origin
        : provider.name === input.name,
    );
    if (known !== undefined && new URL(known.url).origin !== url.origin) {
      throw refuse('exists', `${known.name} is at another address.`, 'Pick another name.');
    }
    const names = all.map((provider) => provider.name);
    const name = known?.name ?? input.name ?? nameFor(url, names);
    if (known === undefined) checkName(name, names);
    this.checkRoom(name);
    this.signIns.get(url.origin)?.abort();
    if (!this.signIns.has(url.origin) && this.signIns.size >= MOST_SIGN_INS) {
      throw refuse('too_many', 'Too many sign-ins wait at once.', 'Finish one of them first.');
    }
    const abort = new AbortController();
    this.signIns.set(url.origin, abort);
    const done = () => {
      if (this.signIns.get(url.origin) === abort) this.signIns.delete(url.origin);
    };
    try {
      const profile = name.includes('.') ? (name.split('.')[0] ?? '') : '';
      const started = await signIn(this.parts, url, profile, abort.signal);
      void this.finish(input.url, known?.url ?? written(url), name, started.key, abort.signal)
        .catch((thrown) => this.parts.log('a sign-in could not be stored', thrown))
        .finally(done);
      return { url: started.url, code: started.code, expiresAt: started.expiresAt };
    } catch (thrown) {
      done();
      throw thrown;
    }
  }

  /** The key came, or it did not: the pages hear which, under the address as it was typed. */
  private async finish(
    typed: string,
    address: string,
    name: string,
    key: Promise<string>,
    signal: AbortSignal,
  ): Promise<void> {
    const { store, push, now } = this.parts;
    try {
      const got = await key;
      const url = new URL(address);
      const models = await this.listOf(url, got, 'first');
      if (signal.aborted) return;
      const old = store.providers().find((provider) => provider.name === name);
      const sort = old?.sort ?? null;
      this.save({ name, url: address, key: got, sort, models, addedAt: old?.addedAt ?? now() });
    } catch (thrown) {
      if (signal.aborted) return; // another took its place, or the member left
      if (problemIn(thrown) === null) this.parts.log('a sign-in failed', thrown);
      push(`sign-in:${typed}`, { t: 'provider.failed', url: typed, why: asProblem(thrown) });
    }
  }

  close(): void {
    this.closed = true;
    for (const abort of this.signIns.values()) abort.abort();
    this.signIns.clear();
  }
}
