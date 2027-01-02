// A task in a real browser: what of it is in sight where a window is low, how the keyboard gets out
// of a terminal, and that the page names its scripts before it is read. No test without a browser
// has a height, a terminal that takes keys, or a loader.
import { e2eTest, expect, type PageLike, pressKey, setViewport } from '@ultimat3/testing';
import { overFake } from '../../../test/visit';

const visit = overFake(0);

const start = async (page: PageLike) => {
  const { run, until } = await visit(page);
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

e2eTest('Escape closes the list of commands and leaves lol at its work', async ({ page }) => {
  const { run, until } = await start(page);
  await run(`document.querySelector('a[href$="/demo1.2"]').click()`);
  const field = `document.querySelector('[data-pane="agent"] textarea')`;
  const list = `document.querySelector('[data-pane="agent"] [role="listbox"]')`;
  await until(`${field} && document.querySelector('[data-pane="agent"] section fieldset')`);
  await run(`${field}.focus()`);
  for (const key of '/mo') await pressKey(page, key);
  await until(list);
  await pressKey(page, 'Escape');
  await until(`!${list}`);
  expect(await run<string>(`${field}.value`)).toBe('/mo');
  // The one after it is for lol: it asks, and then does not any more.
  const asks = `document.querySelector('[data-pane="agent"] section fieldset')`;
  await Bun.sleep(300);
  expect(await run<boolean>(`Boolean(${asks})`)).toBe(true);
  await pressKey(page, 'Escape');
  await until(`!${asks}`);
});

e2eTest('arrows walk all tabs, and Enter gives the keys to the terminal', async ({ page }) => {
  const { run, until } = await start(page);
  await run(`document.querySelector('a[href$="/demo1.1"]').click()`);
  const tabs = `[...document.querySelectorAll('main [role="tab"]')]`;
  const at = `${tabs}.findIndex((one) => one.getAttribute('aria-selected') === 'true')`;
  const typing = `document.activeElement?.classList.contains('xterm-helper-textarea')`;
  await until(`${tabs}.length === 2`);
  await pressKey(page, 'Alt+Shift+T');
  await until(`${tabs}.length === 3 && ${typing}`);
  await pressKey(page, 'Alt+Shift+ArrowUp');
  for (const next of [0, 1, 2]) {
    await pressKey(page, 'ArrowRight');
    await until(`${at} === ${next} && document.activeElement === ${tabs}[${next}]`);
    // Its terminal comes a moment later, and would have them by now.
    await until(`${next} === 0 || document.querySelector('[data-pane]:not([hidden]) .xterm')`);
    await Bun.sleep(200);
    expect(await run<boolean>(`document.activeElement === ${tabs}[${next}]`)).toBe(true);
  }
  await pressKey(page, 'Enter');
  await until(typing);
  await pressKey(page, 'Alt+Shift+ArrowUp');
  await until(`document.activeElement === ${tabs}[2]`);
  await pressKey(page, 'ArrowDown');
  await until(typing);
});

e2eTest('a press on the server selects it: what is typed looks for another', async ({ page }) => {
  const { run, until } = await start(page);
  await pressKey(page, 'n');
  const field = `document.querySelector('dialog [role="combobox"]')`;
  await until(`${field}?.value`);
  // As a mouse leaves it: the cursor where it was pressed.
  await run(`(${field}.focus(), ${field}.setSelectionRange(1, 1), ${field}.click())`);
  await until(`${field}.getAttribute('aria-expanded') === 'true'`);
  for (const key of 'mob') await pressKey(page, key);
  expect(await run<string>(`${field}.value`)).toBe('mob');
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
