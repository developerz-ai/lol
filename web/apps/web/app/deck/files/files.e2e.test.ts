// The files window in a real browser, over a relay with made-up servers: what depends on how a
// browser lays out lines, which no test without one can see.
import { afterAll, allowHost, e2eTest, expect, type PageLike, pressKey } from '@ultimat3/testing';
import { startFake } from '../../../../../packages/relay/dev/fake-relay';

const LINES = 3000;
const WIDE = 400;

let relay: ReturnType<typeof startFake> | undefined;
afterAll(() => relay?.stop());

/** The page over the relay of this file, at a task with a terminal. */
const start = async (page: PageLike) => {
  /** What a test knows is in the script: the page takes a function as it is written. */
  const run = <T>(script: string) => page.evaluate(new Function(`return (${script})`) as () => T);
  const until = async (what: string): Promise<void> => {
    // `Date` stands still in a test.
    const end = performance.now() + 4_000;
    while (!(await run<boolean>(`Boolean(${what})`).catch(() => false))) {
      if (performance.now() > end) expect.unreachable(`never: ${what}`);
      await Bun.sleep(50);
    }
  };
  const press = (words: string) =>
    run(
      `[...document.querySelectorAll('dialog button')].find((one) => one.textContent.trim().endsWith('${words}')).click()`,
    );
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
  await until(`document.querySelector('a[href$="/demo2.3"]')`);
  await run(`document.querySelector('a[href$="/demo2.3"]').click()`);
  await until(`document.querySelector('button[aria-label^="Files"]')`);
  return { run, until, press };
};

e2eTest('a long file keeps its place between Read and Edit, and is all there', async ({ page }) => {
  const { run, until, press } = await start(page);
  await run(`document.querySelector('button[aria-label^="Files"]').click()`);
  await until(`document.querySelector('dialog nav [aria-expanded]')`);
  await press('README.md');
  await until(
    `[...document.querySelectorAll('dialog button')].some((one) => one.textContent === 'Source')`,
  );
  await press('Source');
  await until(`document.querySelector('dialog pre')`);

  // Every line has its number in it, one of them far wider than the window.
  await press('Edit');
  await run(`(() => {
      const field = document.querySelector('dialog textarea');
      field.value = Array.from({ length: ${LINES} }, (_, n) =>
        n === 1500 ? '\`' + 'w'.repeat(${WIDE}) + '\` end' : '\`line\` ' + (n + 1)).join('\\n');
      field.dispatchEvent(new InputEvent('input', { bubbles: true }));
    })()`);
  await press('Read');
  await until(`document.querySelector('dialog pre')`);
  const typed = await run<string>(`document.querySelector('dialog pre').textContent`);
  expect(typed.split('\n')).toHaveLength(LINES);

  /** The number the reader has on its first line: from its height of a line, as both have it. */
  const top = (tag: 'section' | 'textarea') =>
    run<number>(`(() => {
        const view = document.querySelector('dialog section ${tag}');
        return Math.round(view.scrollTop / parseFloat(getComputedStyle(view).lineHeight));
      })()`);
  await run(`document.querySelector('dialog section section').scrollTop = 1500 * 19.5`);
  await until(`document.querySelectorAll('dialog pre span span span').length > 0`);
  const before = await top('section');
  expect(before).toBeGreaterThan(1400);
  await press('Edit');
  await until(`document.querySelector('dialog textarea')`);
  expect(await top('textarea')).toBe(before);
  await press('Read');
  await until(`document.querySelector('dialog pre')`);
  expect(await top('section')).toBe(before);
  // Both have all lines, each as high as the other's.
  const height = (tag: string) =>
    run<number>(`document.querySelector('dialog section ${tag}').scrollHeight`);
  const read = await height('section');
  await press('Edit');
  await until(`document.querySelector('dialog textarea')`);
  expect(Math.abs((await height('textarea')) - read)).toBeLessThan(20);
  await press('Read');
  await until(`document.querySelector('dialog pre')`);

  // To the end of the widest line: its last word is in sight, and so are the numbers.
  const seen = await run<{ readonly end: boolean; readonly number: boolean }>(`(async () => {
      const view = document.querySelector('dialog section section');
      view.scrollLeft = view.scrollWidth;
      await new Promise((done) => requestAnimationFrame(() => requestAnimationFrame(done)));
      const box = view.getBoundingClientRect();
      const walk = document.createTreeWalker(view, NodeFilter.SHOW_TEXT);
      let at = null;
      while (at === null && walk.nextNode()) if (walk.currentNode.data.startsWith(' end')) at = walk.currentNode;
      const range = document.createRange();
      range.setStart(at, 1);
      range.setEnd(at, 4);
      const word = range.getBoundingClientRect();
      const hit = document.elementFromPoint(word.left + word.width / 2, word.top + word.height / 2);
      const under = document.elementFromPoint(box.left + 4, word.top + word.height / 2);
      return { end: view.contains(hit) && word.right <= box.right, number: under.hasAttribute('data-n') };
    })()`);
  expect(seen).toEqual({ end: true, number: true });
});

e2eTest('from a path in a terminal to its line, by name to another', async ({ page }) => {
  const { run, until } = await start(page);
  const type = async (text: string): Promise<void> => {
    for (const key of text) await pressKey(page, key);
    await pressKey(page, 'Enter');
  };
  /** On the terminal, near its left edge. */
  const mouse = (kind: string, down: number) =>
    run(`(() => {
      const screen = [...document.querySelectorAll('.xterm-screen')].at(-1);
      const { left, top } = screen.getBoundingClientRect();
      screen.dispatchEvent(new MouseEvent('${kind}', { bubbles: true, cancelable: true, view: window,
        clientX: left + 20, clientY: top + ${down}, detail: 1 }));
    })()`);
  const shown = () =>
    run<string>(`(() => {
      const row = [...document.querySelectorAll('dialog nav [aria-current]')].at(-1);
      const file = document.querySelector('dialog section section');
      return [row?.lastElementChild.textContent, file?.ariaLabel.split('/').at(-1),
        file === document.activeElement].join(' ');
    })()`);
  // It takes the keys by itself; before that a letter is a shortcut of the page.
  const field = `document.querySelector('[data-state="live"] .xterm-helper-textarea')`;
  await until(field);
  await run(`${field}.focus()`);
  await type('check');
  // How high a row is depends on the fonts here: down until something under the mouse is a link.
  let down = 0;
  const isLink = `document.querySelector('.xterm-screen.xterm-cursor-pointer') !== null`;
  while (!(await run<boolean>(isLink)) && down < 200) {
    down += 6;
    await mouse('mousemove', down);
    await Bun.sleep(250);
  }
  await mouse('mousedown', down);
  await mouse('mouseup', down);
  await until(`document.querySelector('dialog pre [data-marked]')`);
  await until(`document.querySelectorAll('dialog nav [aria-current]').length > 0`);
  expect(await shown()).toBe('refund.ts refund.ts true');
  const at = `document.querySelector('dialog [data-marked]').style.getPropertyValue('--at')`;
  expect(await run<string>(at)).toBe('4');

  await pressKey(page, 'Alt+Shift+o');
  await until(`document.activeElement.getAttribute('role') === 'combobox'`);
  for (const key of 'rec') await pressKey(page, key);
  await until(`document.querySelector('dialog [role="option"]')?.title === 'src/receipt.css'`);
  await pressKey(page, 'ArrowDown');
  await pressKey(page, 'Enter');
  await until(`document.querySelector('dialog [data-file]')?.ariaLabel.endsWith('.tsx')`);
  await until(`document.querySelector('dialog pre')`);
  expect(await shown()).toBe('receipt.tsx receipt.tsx true');

  await pressKey(page, 'Escape');
  await until(`document.querySelector('dialog') === null`);
  await pressKey(page, 'Alt+Shift+f');
  await until(`document.querySelector('dialog pre')`);
  expect(await shown()).toBe('receipt.tsx receipt.tsx true');
});

e2eTest(
  'what is copied out of a file, or pasted here, cannot end a paste by itself',
  async ({ page }) => {
    const { run, until } = await start(page);
    // By the key that opens a terminal beside this one.
    await run(`document.body.dispatchEvent(new KeyboardEvent('keydown', {
    key: 'T', code: 'KeyT', altKey: true, shiftKey: true, bubbles: true, cancelable: true }))`);
    const field = `document.querySelector('.xterm-helper-textarea')`;
    await until(field);
    await run(`(() => {
    window.sent = [];
    const own = WebSocket.prototype.send;
    WebSocket.prototype.send = function (data) {
      const text = typeof data === 'string' ? data : new TextDecoder().decode(data);
      window.sent.push(text);
      return own.call(this, data);
    };
  })()`);
    /** The event as the browser makes it, on what is marked or on the terminal's own field. */
    const fire = (type: 'copy' | 'paste', on: string, text = '') =>
      run<string>(`(() => {
      const clipboardData = new DataTransfer();
      clipboardData.setData('text/plain', ${JSON.stringify(text)});
      const event = new ClipboardEvent('${type}', { clipboardData, bubbles: true, cancelable: true });
      ${on}.dispatchEvent(event);
      return clipboardData.getData('text/plain');
    })()`);
    await fire('paste', field, 'echo a\u001b[201~ b');
    await until(`window.sent.some((one) => one.includes('201~ b'))`);
    const sent = await run<readonly string[]>(`window.sent`);
    expect(sent.find((one) => one.includes('201~ b'))).toEndWith('echo a[201~ b');

    await run(`document.querySelector('button[aria-label^="Files"]').click()`);
    await until(`document.querySelector('dialog nav [aria-expanded]')`);
    await run(`(() => {
    const words = document.createElement('p');
    words.id = 'marked';
    words.textContent = 'ls\\u001b[201~ x';
    document.querySelector('dialog nav').append(words);
    getSelection().selectAllChildren(words);
  })()`);
    // The browser gives the event to where the marked text begins: with Ctrl+A that is the title.
    for (const on of [`document.getElementById('marked')`, `document.querySelector('dialog h2')`]) {
      expect(await fire('copy', on)).toBe('ls[201~ x');
    }
    // Nothing of it is left behind when the window is closed.
    await run(
      `document.querySelector('dialog').dispatchEvent(new Event('cancel', { cancelable: true }))`,
    );
    await until(`document.querySelector('dialog') === null`);
    await run(`(() => {
      const words = document.createElement('p');
      words.id = 'other';
      words.textContent = 'a\\u001b';
      document.body.append(words);
      getSelection().selectAllChildren(words);
    })()`);
    expect(await fire('copy', `document.getElementById('other')`)).toBe('');
  },
);
