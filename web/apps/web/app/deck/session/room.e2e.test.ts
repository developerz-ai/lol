// A task in a real browser: what of it is in sight where a window is low, how the keyboard gets out
// of a terminal, and that the page names its scripts before it is read. No test without a browser
// has a height, a terminal that takes keys, or a loader.
import {
  afterAll,
  allowHost,
  e2eTest,
  expect,
  type PageLike,
  pressKey,
  setViewport,
} from '@ultimat3/testing';
import { startFake } from '../../../../../packages/relay/dev/fake-relay';

let relay: ReturnType<typeof startFake> | undefined;
afterAll(() => relay?.stop());

const start = async (page: PageLike) => {
  const run = <T>(script: string) => page.evaluate(new Function(`return (${script})`) as () => T);
  const until = async (what: string): Promise<void> => {
    // `Date` stands still in a test.
    const end = performance.now() + 4_000;
    while (!(await run<boolean>(`Boolean(${what})`).catch(() => false))) {
      if (performance.now() > end) expect.unreachable(`never: ${what}`);
      await Bun.sleep(50);
    }
  };
  if (relay === undefined) {
    relay = startFake({ port: 0, scenario: 'busy', join: false, pace: 0 });
    allowHost(`127.0.0.1:${relay.port}`);
    await page.goto('/auth/sso/github');
    await until(`location.pathname === '/deck'`);
    await run(`location.hash = '#/join/${encodeURIComponent(`http://127.0.0.1:${relay.port}`)}~x'`);
    await until(`document.body.innerText.includes(':${relay.port}')`);
    await run(`document.querySelector('h2 ~ div button').click()`);
  } else {
    await page.goto('/deck');
  }
  await until(`document.querySelector('a[href$="/demo1.1"]')`);
  return { run, until };
};

const LOG = `document.querySelector('[data-pane="agent"] section[aria-label]')`;
/** The height of it that is in sight: below the head and the tabs, above the line one writes in. */
const SEEN = `(() => {
  const inside = ${LOG}.getBoundingClientRect();
  const page = document.querySelector('main').getBoundingClientRect();
  const x = inside.left + inside.width / 2;
  let seen = 0;
  for (let y = Math.max(0, page.top); y < Math.min(innerHeight, page.bottom); y++) {
    if (${LOG}.contains(document.elementFromPoint(x, y))) seen++;
  }
  return seen;
})()`;
const BACK = `[...document.querySelectorAll('[data-pane="agent"] button')].find((one) => one.innerText.trim() === 'To the end')`;

e2eTest('enlarged to 400 % or on its side, a task can still be read', async ({ page }) => {
  const { run, until } = await start(page);
  // One that is done: where a run ends the reader is put on the head of its report.
  await run(`document.querySelector('a[href$="/demo4.1"]').click()`);
  await until(`${LOG}?.querySelectorAll('li').length > 5`);
  await until(`${LOG}.innerText.includes('Pull requests')`);
  await run(`${BACK}?.click()`);
  await until(`!${BACK}`);
  for (const [width, height, least] of [
    [320, 256, 140],
    [360, 200, 90],
    [844, 390, 240],
  ] as const) {
    await setViewport(page, { width, height });
    // At its end, as before, with the line one writes in.
    await until(`${SEEN} >= ${least}`);
    await until(
      `document.querySelector('[data-pane="agent"] textarea').getBoundingClientRect().bottom <= innerHeight`,
    );
    await run(`document.querySelector('main').scrollTop -= 500`);
    await until(`${BACK}?.getBoundingClientRect().bottom <= innerHeight`);
    expect(await run<number>(SEEN)).toBeGreaterThanOrEqual(least);
    await run(`${BACK}.click()`);
    await until(`!${BACK}`);
  }
  // Turned upright again the log scrolls by itself, and is where it was.
  await setViewport(page, { width: 390, height: 844 });
  await until(`${LOG}.scrollTop > 0`);
  await until(`${LOG}.scrollHeight - ${LOG}.clientHeight - ${LOG}.scrollTop < 2`);
  await setViewport(page, { width: 1280, height: 720 });
});

e2eTest('the keyboard gets out of a terminal, and back into it', async ({ page }) => {
  const { run, until } = await start(page);
  await run(`document.querySelector('a[href$="/demo2.3"]').click()`);
  const typing = `document.activeElement?.classList.contains('xterm-helper-textarea')`;
  await until(typing);
  await pressKey(page, 'Tab');
  await until(typing);
  await pressKey(page, 'Alt+Shift+ArrowUp');
  await until(`document.activeElement.getAttribute('role') === 'tab'`);
  await pressKey(page, 'Alt+Shift+ArrowDown');
  await until(typing);
  await pressKey(page, 'Alt+Shift+ArrowLeft');
  await until(`document.activeElement.closest('[data-sidebar]')`);
  await pressKey(page, 'Alt+Shift+ArrowRight');
  await until(typing);
});

e2eTest('every script the deck starts with is named in its page', async ({ page }) => {
  const { run } = await start(page);
  const named = await run<readonly string[]>(
    `[...document.querySelectorAll('link[rel="modulepreload"]')].map((one) => new URL(one.href).pathname)`,
  );
  const all = await run<readonly string[]>(`(async () => {
    const entry = document.querySelector('[data-x-entry]').getAttribute('data-x-entry');
    const found = new Set([entry]);
    for (const at of found) {
      const source = await (await fetch(at)).text();
      for (const [, name] of source.matchAll(/\\b(?:from|import) ?"\\.\\/([^"]+)"/g)) found.add('/islands/' + name);
    }
    return [...found];
  })()`);
  expect(all.length).toBeGreaterThan(1);
  expect(all.filter((each) => !named.includes(each))).toEqual([]);
});
