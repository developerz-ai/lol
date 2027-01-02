// A whole host on a test server, as the relay has one, and what it told.
import type { Box, Session, Step, StepId } from '@web/protocol';
import { Host, type HostOptions } from '../host';
import type { BoxSpec, KeyPair, ProviderSecret } from '../port';
import { makeGate } from '../ssh/gate';
import { makeNotes } from './box';
import fakeGh from './gh.sh' with { type: 'text' };
import fakeLol from './lol.sh' with { type: 'text' };
import { makeTestKey, type Sshd } from './sshd';

export interface TestHost extends AsyncDisposable {
  readonly host: Host;
  readonly kept: Map<string, string>;
  readonly boxes: Box[];
  readonly gone: string[];
  providers: readonly ProviderSecret[];
  token: string | null;
  key: KeyPair;
  vitals: number;
  /** Waits until `done` is true; looked at whenever the host tells something. */
  until(done: () => boolean): Promise<void>;
  session(id: string): Session | undefined;
}

export const keyPair = (): KeyPair => ({
  ...makeTestKey(),
  fingerprint: 'SHA256:x',
  source: 'made',
});

/** Puts a lol and a gh there, and an installer that would bring the lol. */
export const furnish = async (sshd: Sshd): Promise<void> => {
  await sshd.write('bin/gh', fakeGh, 0o755);
  await sshd.write('dist/lol', fakeLol, 0o755);
  await sshd.write(
    'install.sh',
    'mkdir -p ~/.local/bin && cp ~/dist/lol ~/.local/bin/lol && echo installed >>~/installs\n',
  );
};

export const startHost = (
  sshd: Sshd,
  options: HostOptions & {
    readonly kept?: Map<string, string>;
    readonly spec?: Partial<BoxSpec>;
    /** Nobody has said yes to its host key yet. */
    readonly isNew?: boolean;
  } = {},
): TestHost => {
  const waiting = new Set<() => void>();
  const look = (): void => {
    for (const each of waiting) each();
  };
  const kept = options.kept ?? new Map<string, string>();
  if (!options.isNew && !kept.has('hostkey')) kept.set('hostkey', sshd.hostKey);
  const spec: BoxSpec = {
    id: 'b1',
    name: 'box-1',
    host: 'box-1.example.com',
    port: sshd.port,
    user: 'dev',
    order: 0,
    limit: 2,
    ...options.spec,
  };
  const host = new Host(
    {
      spec,
      member: 'ann',
      key: () => test.key,
      oldKey: () => null,
      providers: () => test.providers,
      defaults: () => ({ model: null }),
      notes: makeNotes(kept),
      dial: () => Promise.resolve('127.0.0.1'),
      githubToken: () => Promise.resolve(test.token),
    },
    {
      signedIn: () => undefined,
      box: (box) => {
        test.boxes.push(box);
        look();
      },
      vitals: () => {
        test.vitals += 1;
        look();
      },
      session: look,
      sessionGone: (id) => {
        test.gone.push(id);
        look();
      },
    },
    {
      gate: makeGate(),
      pauses: [0],
      againMs: 0,
      installer: `file://${sshd.home}/install.sh`,
      ...options,
    },
  );
  const test: TestHost = {
    host,
    kept,
    boxes: [],
    gone: [],
    providers: [],
    token: null,
    key: keyPair(),
    vitals: 0,
    until: (done) =>
      new Promise((resolve) => {
        const check = (): void => {
          if (!done()) return;
          waiting.delete(check);
          resolve();
        };
        waiting.add(check);
        check();
      }),
    session: (id) => host.sessions().find((each) => each.id === id),
    [Symbol.asyncDispose]: () => host.close(),
  };
  return test;
};

export const step = ({ host }: TestHost, id: StepId): Step | undefined =>
  host.box().setup.find((each) => each.id === id);

export const online = (it: TestHost): Promise<void> =>
  it.until(() => it.host.box().state === 'online');
