// The real relay with scripted servers: no SSH, no network, any token. For the page's own seats.
//   bun web/packages/relay/dev/fake-relay.ts --port 4100 [--scenario empty|busy|trouble] [--join] [--pace 1]
// With --join nobody is a member yet and the password is "lol". --pace 0.1 is ten times as fast.
import { parseArgs } from 'node:util';
import type { Me } from '@web/protocol';
import type { KeyPair, Ssh } from '../src/box/port';
import { refuse } from '../src/problem';
import type { Fetch } from '../src/providers/models';
import { startRelay } from '../src/server';
import { Store } from '../src/store/store';
import { type BoxPlot, ScriptedBox } from './box';
import { SCENARIOS, type ScenarioName } from './scenario';

const ME: Me = { uid: 'gh:1', login: 'octo-dev', name: 'Octo Dev', avatar: null };
const HOUR = 3_600_000;

const makeKey = (): KeyPair => {
  const word = crypto.randomUUID().replaceAll('-', '');
  return {
    publicKey: `ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAI${word}${word.slice(0, 11)} lol-relay`,
    fingerprint: `SHA256:${word}${word.slice(0, 11)}`,
    source: 'made',
    privateKey: 'scripted',
  };
};

const MODELS = [
  'anthropic/claude-opus-5-6',
  'anthropic/claude-haiku-5-5',
  'openai/gpt-6-luna',
  'z-ai/glm-5.4',
  'moonshotai/kimi-k3',
  'deepseek/deepseek-v4',
];

/** Providers as the page meets them: `bad` in a key is refused, `down` in a host never answers. */
const scriptedFetch =
  (pace: number): Fetch =>
  async (address, init) => {
    const url = new URL(address);
    await Bun.sleep(400 * pace);
    if (url.host.includes('down')) throw refuse('unreachable', `${url.host} does not answer.`);
    const { origin } = url;
    if (url.pathname.endsWith('/oauth-authorization-server')) {
      if (!url.host.includes('router')) return new Response(null, { status: 404 });
      return Response.json({
        grant_types_supported: ['urn:ietf:params:oauth:grant-type:device_code'],
        device_authorization_endpoint: `${origin}/device`,
        token_endpoint: `${origin}/token`,
      });
    }
    if (url.pathname === '/device') {
      approvals.set(origin, Date.now() + 8_000 * pace);
      return Response.json({
        device_code: 'scripted',
        user_code: 'LOLX-4242',
        verification_uri_complete: `${origin}/approve?code=LOLX-4242`,
        expires_in: 600,
        interval: 2,
      });
    }
    if (url.pathname === '/token') {
      if (Date.now() < (approvals.get(origin) ?? 0)) {
        return Response.json({ error: 'authorization_pending' }, { status: 400 });
      }
      return Response.json({ access_token: 'mar_live_scripted_9z8y' });
    }
    const headers = new Headers(init.headers);
    const key = headers.get('authorization') ?? headers.get('x-api-key') ?? '';
    if (key.includes('bad')) return new Response(null, { status: 401 });
    return Response.json({ data: MODELS.map((id) => ({ id, name: id.split('/')[1] })) });
  };
const approvals = new Map<string, number>();

export interface FakeOptions {
  readonly port: number;
  readonly scenario: ScenarioName;
  readonly join: boolean;
  /** What every scripted wait is multiplied with: 1 is real time, 0 is at once. */
  readonly pace: number;
}

export const startFake = ({ port, scenario, join, pace }: FakeOptions) => {
  const { boxes, providers } = SCENARIOS[scenario];
  const store = Store.open(':memory:', 'scripted secret, nothing in it is real');
  const plots = new Map<string, BoxPlot>();
  if (!join) {
    store.join(ME, makeKey(), Date.now());
    const mine = store.of(ME.uid);
    for (const [order, { name, host, user, plot }] of boxes.entries()) {
      const id = `demo${order + 1}`;
      plots.set(id, plot);
      mine.addBox({ id, name, host, user, port: 22, order, limit: 2 });
    }
    for (const provider of providers) {
      mine.saveProvider({ ...provider, sort: null, models: MODELS.length, addedAt: Date.now() });
    }
  }
  const ssh: Ssh = {
    host: (env, events) => new ScriptedBox(env, events, plots.get(env.spec.id), pace),
    makeKey: async () => makeKey(),
    readKey: async (privateKey) => {
      if (!privateKey.includes('PRIVATE KEY')) {
        throw refuse('invalid', 'This is not a private key.', 'It starts with -----BEGIN.');
      }
      return { ...makeKey(), source: 'brought' };
    },
  };
  return startRelay({
    store,
    ssh,
    verifier: { verify: async () => ({ me: ME, until: Date.now() + HOUR }) },
    notifier: { send: async () => 'sent' },
    dial: async (host) => host,
    password: 'lol',
    info: { id: 'demo', name: 'demo relay', version: '0.0.0' },
    hub: null,
    hostname: '127.0.0.1',
    port,
    proxies: 0,
    fetch: scriptedFetch(pace),
    sleep: (millis) => Bun.sleep(millis * pace),
    log: (line, thrown) => console.error(line, thrown ?? ''),
  });
};

if (import.meta.main) {
  const { values } = parseArgs({
    options: {
      port: { type: 'string', default: '4100' },
      scenario: { type: 'string', default: 'busy' },
      join: { type: 'boolean', default: false },
      pace: { type: 'string', default: '1' },
    },
  });
  const isScenario = (name: string): name is ScenarioName => Object.hasOwn(SCENARIOS, name);
  if (!isScenario(values.scenario)) {
    console.error(`no scenario ${values.scenario}: ${Object.keys(SCENARIOS).join(', ')}`);
    process.exit(2);
  }
  const relay = startFake({
    port: Number(values.port),
    scenario: values.scenario,
    join: values.join,
    pace: Number(values.pace),
  });
  console.log(`fake relay: ws://127.0.0.1:${relay.port}/ws · scenario ${values.scenario}`);
  const stop = () => void relay.stop().then(() => process.exit(0));
  process.on('SIGINT', stop);
  process.on('SIGTERM', stop);
}
