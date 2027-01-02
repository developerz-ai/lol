// The deck on a phone, in a real browser: what of it is in sight over the keyboard, and where a page
// stands that one comes back to. No test without a browser has a height or a scrollbar.
import { e2eTest, expect, type PageLike, pressKey, setViewport } from '@ultimat3/testing';
import { overFake } from '../../../test/visit';

const SMALL = { width: 360, height: 640 };
const ON_ITS_SIDE = { width: 844, height: 390 };

const visit = overFake(1);

const start = async (page: PageLike, size: { readonly width: number; readonly height: number }) => {
  const { run, until } = await visit(page);
  await setViewport(page, size);
  await until(`document.querySelector('main a[href$="/demo1.1"]')`);
  return {
    run,
    until,
    go: (hash: string) => run(`void (location.hash = '${hash}')`),
    press: async (words: string): Promise<void> => {
      const button = `[...document.querySelectorAll('button')].findLast((one) =>
        one.checkVisibility() && [one.ariaLabel, one.innerText.trim()].includes('${words}'))`;
      await until(button);
      await run(`${button}.click()`);
    },
    /** The phone says what is left to see: how high it is, and where it begins. */
    keyboard: (height: number, offsetTop = 0) =>
      run(`(() => {
        for (const [name, value] of Object.entries({ height: ${height}, offsetTop: ${offsetTop} }))
          Object.defineProperty(visualViewport, name, { configurable: true, value });
        visualViewport.dispatchEvent(new Event('resize'));
      })()`),
    noKeyboard: () =>
      run(`(() => {
        delete visualViewport.height;
        delete visualViewport.offsetTop;
        visualViewport.dispatchEvent(new Event('resize'));
      })()`),
  };
};

/** All of it is over the keyboard, and nothing else lies over it. */
const inSight = (found: string): string => `(() => {
  const one = ${found};
  const { left, top, right, bottom } = one.getBoundingClientRect();
  const { offsetTop, height } = visualViewport;
  const over = document.elementFromPoint((left + right) / 2, (top + bottom) / 2);
  return top >= offsetTop && bottom <= offsetTop + height && one.contains(over);
})()`;
const FIELD = 'document.activeElement';
const button = (words: string): string =>
  `[...document.querySelectorAll('button')].findLast((one) => one.innerText.trim() === '${words}')`;
const LINE = `document.querySelector('[data-pane="agent"] textarea')`;
const SEND = `document.querySelector('[data-pane="agent"] button[aria-label="Send"]')`;
const TOP = `document.querySelector('main').scrollTop`;

e2eTest('a field that is typed in is over the keyboard, wherever it stood', async ({ page }) => {
  const { run, until, go, press, keyboard, noKeyboard } = await start(page, SMALL);
  await go('#/settings/key');
  await press('Use a key of your own');
  await until(`${FIELD}.tagName === 'TEXTAREA'`);
  // The browser has moved what it shows to the field, and then the page takes that place.
  await keyboard(360, 280);
  await until(inSight(FIELD));
  // Or it has not, as the page was faster.
  await noKeyboard();
  await run(`document.querySelector('main').scrollTop = 0`);
  await keyboard(360);
  await until(inSight(FIELD));
  // Who looks elsewhere meanwhile is not called back.
  await run(`document.querySelector('main').scrollTop = 0`);
  await keyboard(360, 20);
  await Bun.sleep(100);
  expect(await run<number>(TOP)).toBe(0);
  await noKeyboard();
});

e2eTest('a long line to lol keeps its buttons over the keyboard', async ({ page }) => {
  const { run, until, keyboard, noKeyboard } = await start(page, SMALL);
  const write = (text: string) =>
    run(`(() => {
      ${LINE}.focus();
      ${LINE}.value = ${JSON.stringify(text)};
      ${LINE}.dispatchEvent(new InputEvent('input', { bubbles: true }));
    })()`);
  await run(`document.querySelector('main a[href$="/demo1.1"]').click()`);
  await until(LINE);
  for (const [height, from] of [
    [360, 280],
    [300, 340],
  ] as const) {
    await keyboard(height, from);
    await write(Array.from({ length: 20 }, (_, n) => `line ${n}`).join('\n'));
    await until(inSight(SEND));
    // Every command can be had: the first is the one that is marked.
    await write('/');
    await until(`document.querySelector('[role="option"][aria-selected="true"]')`);
    for (const which of ['first', 'last']) {
      const offer = `document.querySelector('[role="listbox"] > :${which}-child')`;
      await run(`${offer}.scrollIntoView({ block: 'nearest' })`);
      await until(inSight(offer));
    }
  }
  await write('');
  await noKeyboard();
});

e2eTest('a sheet stands on the keyboard with its button', async ({ page }) => {
  const { run, until, press, keyboard, noKeyboard } = await start(page, SMALL);
  await press('New task');
  await until(`${FIELD}.tagName === 'TEXTAREA'`);
  await keyboard(360);
  await until(`${inSight(FIELD)} && ${inSight(button('Start'))}`);
  // On its side there is no room for its head as well.
  await setViewport(page, ON_ITS_SIDE);
  await keyboard(180, 40);
  await until(`${inSight(FIELD)} && ${inSight(button('Start'))}`);
  await noKeyboard();
  await pressKey(page, 'Escape');
  await until(`document.querySelector('dialog') === null`);

  await setViewport(page, SMALL);
  await press('Add server');
  await until(`${FIELD}.tagName === 'TEXTAREA'`);
  await run(`document.querySelector('dialog input[type="password"]').focus()`);
  await keyboard(360, 200);
  const add = `document.querySelector('dialog').querySelectorAll('button')`;
  await until(`${inSight(FIELD)} && ${inSight(`[...${add}].at(-1)`)}`);
  await noKeyboard();
  await pressKey(page, 'Escape');
  await until(`document.querySelector('dialog') === null`);

  // The list of all there is to go to: its last row can be had.
  await press('Switch');
  await press('Task, server or folder');
  await until(`document.querySelectorAll('dialog [role="option"]').length > 20`);
  await keyboard(360, 60);
  const last = `document.querySelector('dialog [role="listbox"] > :last-child')`;
  // Again on each look: the tasks go on, and the list with them.
  await until(
    `(${last}.scrollIntoView({ block: 'nearest' }), ${inSight(last)} && ${inSight(FIELD)})`,
  );
  await noKeyboard();
  await pressKey(page, 'Escape');
});

e2eTest(
  'the files window ends at the keyboard, and finds a file at any width',
  async ({ page }) => {
    const { run, until, press, keyboard, noKeyboard } = await start(page, {
      width: 900,
      height: 700,
    });
    await run(`document.querySelector('main a[href$="/demo2.3"]').click()`);
    await press('Files');
    await until(`document.querySelector('dialog [role="treeitem"]')`);
    // Narrower, it is a sheet that rises from below: what moves yet is not under a keyboard.
    await setViewport(page, { width: 700, height: 700 });
    await pressKey(page, 'Control+p');
    await until(`${FIELD}.getAttribute('role') === 'combobox'`);
    for (const key of 're') await pressKey(page, key);
    const found = `document.querySelector('dialog [role="option"]').parentElement`;
    await until(`${found}.getBoundingClientRect().height > 200`);
    await Bun.sleep(400);
    expect(await run<number>(`${found}.getBoundingClientRect().height`)).toBeGreaterThan(200);
    await keyboard(380, 100);
    await until(`document.querySelector('dialog').getBoundingClientRect().bottom === 480`);
    await until(`${found}.getBoundingClientRect().bottom <= 480`);
    await noKeyboard();
  },
);

e2eTest('a page opens at its top, and Back leads to where one was', async ({ page }) => {
  const { run, until, press, go } = await start(page, SMALL);
  const back = () => run('void history.back()');
  const settings = `document.querySelector('a[href="#/settings/key"]')`;
  /** As by a hand: the page has heard of it before the next press. */
  const scroll = (to: number) =>
    run(`new Promise((heard) => {
      const main = document.querySelector('main');
      main.addEventListener('scroll', () => heard(true), { once: true });
      main.scrollTop = ${to};
    })`);
  // The servers come one after the other: until they are there the page is too short for that.
  await until(`document.querySelector('main').scrollHeight - innerHeight > 1500`);
  await scroll(1500);
  expect(await run<number>(TOP)).toBe(1500);
  await run(`document.querySelector('main a[href$="/demo3"]').click()`);
  await until(
    `location.hash.endsWith('/demo3') && document.body.innerText.includes('Top programs')`,
  );
  await until(`${TOP} === 0`);
  await scroll(120);
  // A sheet goes as it came.
  await press('Switch');
  await until(`document.querySelector('dialog')`);
  await back();
  await until(`document.querySelector('dialog') === null`);
  expect(await run<number>(TOP)).toBe(120);
  await go('#/settings');
  await until(`${settings} && ${TOP} === 0`);
  await back();
  await until(`${TOP} === 120`);
  await back();
  await until(`${TOP} === 1500`);
  await run('void history.forward()');
  await until(`${TOP} === 120`);

  // Where the page scrolls what lol wrote, that stays at its end.
  await setViewport(page, ON_ITS_SIDE);
  await back();
  await run(`document.querySelector('main a[href$="/demo4.1"]').click()`);
  await until(`document.querySelector('[data-pane="agent"]')?.innerText.includes('Pull requests')`);
  await until(`${TOP} > 0`);
});

e2eTest('a notice lies over nothing one types into or presses', async ({ page }) => {
  const { run, until, keyboard, noKeyboard } = await start(page, SMALL);
  await run(`document.querySelector('main a[href$="/demo1.1"]').click()`);
  await until(LINE);
  // A command that only lol's own terminal answers: a notice says so.
  await run(`(() => {
    ${LINE}.value = '/resume';
    ${LINE}.dispatchEvent(new InputEvent('input', { bubbles: true }));
  })()`);
  await run(`${SEND}.click()`);
  const notice = `document.querySelector('section[aria-label="Notices"] li')`;
  await until(notice);
  const clear = `${notice}.getBoundingClientRect().bottom <= ${LINE}.getBoundingClientRect().top`;
  await until(clear);
  await keyboard(360, 280);
  await until(`${clear} && ${notice}.getBoundingClientRect().top >= 280`);
  await noKeyboard();
});
