// The sessions of a test server, with the real probe, tmux and scripts, and a lol that only keeps
// the link (lol.sh).
import type { Session, SessionState } from '@web/protocol';
import { refuse } from '../../problem';
import type { Notes } from '../port';
import { type Probe, startProbe, TOO_LOUD } from '../probe';
import { Sessions } from '../sessions';
import { quote } from '../ssh/command';
import { testLine } from './line';
import fakeLol from './lol.sh' with { type: 'text' };
import { type Sshd, type SshdOptions, startSshd } from './sshd';

export const makeNotes = (kept = new Map<string, string>()): Notes => ({
  get: (name) => kept.get(name) ?? null,
  set: (name, value) => {
    if (value === null) kept.delete(name);
    else kept.set(name, value);
  },
  names: (prefix) => [...kept.keys()].filter((name) => name.startsWith(prefix)),
});

export interface TestBox extends AsyncDisposable {
  readonly sshd: Sshd;
  readonly line: ReturnType<typeof testLine>['line'];
  readonly sessions: Sessions;
  readonly notes: Notes;
  readonly gone: string[];
  limit: number;
  /** Waits until the session is so, and gives it. */
  until(id: string, state: SessionState | ((session: Session) => boolean)): Promise<Session>;
  untilGone(id: string): Promise<void>;
  /** The probe looks at everything, as it does by itself every ten seconds. */
  all(): void;
  /** A second relay: nothing in memory, the same box. */
  again(): Promise<Sessions>;
}

export const startBox = async (
  options: SshdOptions & { readonly lol?: boolean } = {},
): Promise<TestBox> => {
  const sshd = await startSshd(options);
  if (options.lol !== false) await sshd.write('.local/bin/lol', fakeLol, 0o755);
  await sshd.shell('mkdir -p workspace/acme/shop');
  const link = testLine(sshd);
  link.line.open();
  await link.next();
  const notes = makeNotes();
  const waiting = new Set<() => void>();
  const look = (): void => {
    for (const each of waiting) each();
  };
  const probes: Probe[] = [];

  const watch = async (): Promise<Sessions> => {
    let probe: Probe | undefined;
    const sessions = new Sessions({
      box: 'b1',
      notes,
      limit: () => box.limit,
      model: () => null,
      run: (script, run) => link.line.run(script, run),
      keep: () => true,
      poke: () => probe?.now(),
      changed: look,
      gone: (id) => {
        box.gone.push(id);
        look();
      },
    });
    const ready = Promise.withResolvers<void>();
    sessions.begin();
    probe = await startProbe(
      link.line,
      (what, size) => {
        sessions.hear(what, size);
        if (what.t === 'vitals') ready.resolve();
        look();
      },
      () => undefined,
      () => {
        throw refuse(TOO_LOUD.code, TOO_LOUD.message);
      },
    );
    probes.push(probe);
    await ready.promise;
    return sessions;
  };

  const box: TestBox = {
    sshd,
    line: link.line,
    notes,
    gone: [],
    limit: 2,
    sessions: undefined as unknown as Sessions,
    until: (id, state) =>
      new Promise((resolve) => {
        const check = (): void => {
          const session = box.sessions.list().find((each) => each.id === id);
          if (session === undefined) return;
          if (typeof state === 'string' ? session.state !== state : !state(session)) return;
          waiting.delete(check);
          clearInterval(poke);
          resolve(session);
        };
        // The probe looks every few seconds by itself; a test does not wait for that.
        const poke = setInterval(() => probes.at(-1)?.now(), 40);
        waiting.add(check);
        check();
      }),
    untilGone: (id) =>
      new Promise((resolve) => {
        const check = (): void => {
          if (!box.gone.includes(id)) return;
          waiting.delete(check);
          clearInterval(poke);
          resolve();
        };
        const poke = setInterval(() => probes.at(-1)?.now(), 40);
        waiting.add(check);
        check();
      }),
    all: () => probes.at(-1)?.all(),
    again: async () => {
      for (const probe of probes.splice(0)) probe.close();
      return watch();
    },
    [Symbol.asyncDispose]: async () => {
      link[Symbol.dispose]();
      await sshd[Symbol.asyncDispose]();
    },
  };
  Object.assign(box, { sessions: await watch() });
  return box;
};

/** Types a line into a shell, as somebody does. */
export const type = (box: TestBox, id: string, line: string): Promise<string> =>
  box.sshd.shell(`tmux -L lol send-keys -t ${id.split('.')[1]} ${quote(line)} Enter`);
