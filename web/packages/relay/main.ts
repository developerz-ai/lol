// The container's one program: wiring and signals. What it does beside running: src/commands.ts.
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { ssh } from './src/box';
import { runCommand } from './src/commands';
import { type Config, databaseOf, readConfig } from './src/config';
import { startFront } from './src/front/front';
import { hubNotifier } from './src/notify';
import { dialWith } from './src/reach';
import { run } from './src/run';
import { type Relay, startRelay } from './src/server';
import { Store } from './src/store/store';
import { hubVerifier } from './src/token';

const JOIN = join(tmpdir(), 'lol-relay-join');
const WHY = join(tmpdir(), 'lol-relay-why');
const CONSOLE = join(tmpdir(), 'lol-relay-console', 'socket');
/** Longer than the five seconds a goodbye may take, and less than the ten that Docker gives. */
const STOP_WITHIN = 8_000;

/** A fault's own words only: what was asked may hold a key. */
const log = (line: string, thrown?: unknown): void => {
  const why = thrown instanceof Error ? ` ${thrown.stack ?? thrown.message}` : '';
  console.log(`${new Date().toISOString()} ${line}${why}`);
};

const start = async (config: Config): Promise<void> => {
  const { hub, tls } = config;
  const store = Store.open(databaseOf(config), config.secret);
  const openRelay = (origin: string, isOnTrial: () => boolean): Relay =>
    startRelay({
      isOnTrial,
      store,
      ssh,
      verifier: hubVerifier({ hub, audience: origin, now: Date.now }),
      notifier: hubNotifier({ hub, log }),
      dial: dialWith(config.lan),
      password: config.password,
      info: {
        id: store.id(),
        name: config.name ?? new URL(origin).hostname,
        version: config.version,
      },
      hub,
      hostname: tls ? '127.0.0.1' : '0.0.0.0',
      port: config.port,
      proxies: config.proxies,
      console: CONSOLE,
      log,
    });
  const running = run({
    config,
    openRelay,
    startFront,
    fetch,
    tmp: tmpdir(),
    joinFile: JOIN,
    whyFile: WHY,
    log,
  });
  let stopping = false;
  const stop = async (): Promise<void> => {
    if (stopping) return;
    stopping = true;
    setTimeout(() => process.exit(1), STOP_WITHIN).unref();
    await (await running).stop();
    process.exit(0);
  };
  process.on('SIGTERM', () => void stop());
  process.on('SIGINT', () => void stop());
  await (await running).ready;
};

const main = async (): Promise<void> => {
  try {
    const code = await runCommand(process.argv.slice(2), {
      env: process.env,
      fetch,
      out: (line) => console.log(line),
      err: (line) => console.error(line),
      joinFile: JOIN,
      whyFile: WHY,
      console: CONSOLE,
      stdin: () => Bun.stdin.text(),
    });
    if (code !== null) process.exit(code);
    await start(readConfig(process.env));
  } catch (thrown) {
    // One line that says what to do, not a stack: it is read in `docker logs`.
    console.error(thrown instanceof Error ? thrown.message : String(thrown));
    process.exit(1);
  }
};

// No `await` out here: the image holds this as bytecode, and that takes none.
if (import.meta.main) void main();
