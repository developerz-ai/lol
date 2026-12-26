// The four pictures of the deck on the home page: this tree's page over a relay with made-up servers.
// Usage: bun apps/web/dev/deck-pictures.ts     needs Chrome or Chromium; look at them, then run pictures.ts
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { defineError } from '@ultimat3/core/page';

const WEB = join(import.meta.dir, '../../..');
const ASSETS = join(import.meta.dir, '../site/assets');
const PORT = 4330;
const RELAY = 4331;
const HUB = `http://localhost:${PORT}`;

/** What the home page's `<img>` says, in points and how many pixels each has. */
const SCREENS = [
  { name: 'desktop', width: 1280, height: 800, deviceScaleFactor: 1.25, mobile: false },
  { name: 'phone', width: 390, height: 844, deviceScaleFactor: 2, mobile: true },
];

const NeverSeenError = defineError({
  code: 'X_LOL_DECK_PICTURE',
  title: 'the deck never came to where its picture is taken',
  status: 500,
  cause: ({ what }: { what: string }) => `waited a minute for ${what}`,
  fix: () => 'open the deck over the fake relay by hand, and mend this step of deck-pictures.ts',
});

const until = async (what: string, seen: () => Promise<boolean>): Promise<void> => {
  const end = Date.now() + 60_000;
  while (!(await seen().catch(() => false))) {
    if (Date.now() > end) throw new NeverSeenError({ what });
    await Bun.sleep(100);
  }
};

// A hub of its own: in the database of `bun run dev` are other relays, and maybe dead ones.
const state = await mkdtemp(join(tmpdir(), 'deck-pictures-'));
const env = {
  ...process.env,
  ULTIMATE_STATE_DIR: state,
  PORT: `${PORT}`,
  METRICS_PORT: `${PORT + 9}`,
};
const quiet = { cwd: WEB, env, stdout: 'ignore', stderr: 'inherit' } as const;
await Bun.spawn(['bunx', 'x', 'db', 'migrate'], quiet).exited;
const servers = [
  Bun.spawn(['bunx', 'x', 'dev', '--port', `${PORT}`], quiet),
  Bun.spawn(['bun', 'packages/relay/dev/fake-relay.ts', '--port', `${RELAY}`], quiet),
];

try {
  await until('the hub', async () => {
    const signal = AbortSignal.timeout(10_000);
    return (await fetch(`${HUB}/sign-in`, { signal })).ok;
  });
  await using view = new Bun.WebView({ width: 1280, height: 800, backend: 'chrome' });
  const page = <T>(script: string): Promise<T> => view.evaluate<T>(script);

  await view.navigate(`${HUB}/auth/sso/github`);
  await until('the deck', () => page(`location.pathname === '/deck'`));
  await view.cdp('Emulation.setScrollbarsHidden', { hidden: true });
  // The fake relay takes this password, and every other.
  await page(`location.hash = '#/join/${encodeURIComponent(`http://127.0.0.1:${RELAY}`)}~lol'`);
  await until('the question', () => page(`document.body.innerText.includes(':${RELAY}')`));
  await view.click('h2 ~ div button');
  // A terminal under the first task of the first server.
  await view.click('a[href$="/demo1.1"]');
  await until('the task', () => page(`document.querySelector('textarea') !== null`));
  await view.press('t', { modifiers: ['Alt', 'Shift'] });
  await until('the terminal', () => page(`document.querySelector('.xterm') !== null`));
  await page(`location.hash = '#/'`);
  // Off the rows: the one under it is lit.
  await view.cdp('Input.dispatchMouseEvent', { type: 'mouseMoved', x: 0, y: 0 });

  for (const { name, ...screen } of SCREENS) {
    await view.cdp('Emulation.setDeviceMetricsOverride', screen);
    for (const look of ['light', 'dark']) {
      // As the settings do it. What the system prefers is read once, when the page loads.
      await page(`document.documentElement.dataset.theme = '${look}'`);
      // What fades from one look to the other is through.
      await Bun.sleep(1_000);
      const file = join(ASSETS, `deck-${name}-${look}.webp`);
      const png = await view.screenshot({ encoding: 'buffer', format: 'png' });
      const bytes = await new Bun.Image(png).webp({ lossless: true }).write(file);
      process.stdout.write(`${(bytes / 1024).toFixed(1).padStart(6)} kB  ${file}\n`);
    }
  }
} finally {
  for (const server of servers) server.kill();
  await Promise.all(servers.map((server) => server.exited));
  await rm(state, { recursive: true, force: true });
}
