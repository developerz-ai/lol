// The files window in a real browser, over a relay with made-up servers: what depends on how a
// browser lays out lines, which no test without one can see.
import {
  afterAll,
  allowHost,
  consoleMessages,
  e2eTest,
  expect,
  type PageLike,
  pressKey,
  setViewport,
} from '@ultimat3/testing';
import { startFake } from '../../../../../packages/relay/dev/fake-relay';

const FILES = `[...document.querySelectorAll('main button')].find((one) => one.innerText.trim() === 'Files')`;
const ROWS = `[...document.querySelectorAll('dialog [role="treeitem"]')]`;
/** The row of a file or folder, by its name without the letters of its sign. */
const row = (name: string): string =>
  `${ROWS}.find((one) => one.children[1].textContent === ${JSON.stringify(name)})`;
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
      `[...document.querySelectorAll('dialog button, dialog [role="treeitem"]')].find((one) => one.textContent.trim().endsWith('${words}')).click()`,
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
    // Each case has a window nobody was in before: it would open where the last one left it.
    await page.goto('/deck');
    await run(`sessionStorage.removeItem('lol.files')`);
  }
  await until(`document.querySelector('a[href$="/demo2.3"]')`);
  await run(`document.querySelector('a[href$="/demo2.3"]').click()`);
  await until(FILES);
  return { run, until, press };
};

e2eTest('a long file keeps its place between Read and Edit, and is all there', async ({ page }) => {
  const { run, until, press } = await start(page);
  await run(`${FILES}.click()`);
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

  /** The number the reader has on its first line: from its height of a line. */
  const top = () =>
    run<number>(`(() => {
        const view = document.querySelector('dialog section section');
        return Math.round(view.scrollTop / parseFloat(getComputedStyle(view).lineHeight));
      })()`);
  await run(`document.querySelector('dialog section section').scrollTop = 1500 * 19.5`);
  await until(`document.querySelectorAll('dialog pre span span span').length > 0`);
  const before = await top();
  expect(before).toBeGreaterThan(1400);
  await press('Edit');
  await until(`document.querySelector('dialog textarea')`);
  expect(await top()).toBe(before);
  // The field lies over the lines, and is as high as all of them.
  const height = (tag: string) =>
    run<number>(`document.querySelector('dialog section ${tag}').scrollHeight`);
  expect(Math.abs((await height('textarea')) - (await height('pre')))).toBeLessThan(20);
  await press('Read');
  await until(`document.querySelector('dialog textarea') === null`);
  expect(await top()).toBe(before);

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
      const row = ${ROWS}.find((one) => one.ariaSelected === 'true');
      const file = document.querySelector('dialog section section');
      return [row?.children[1].textContent, file?.ariaLabel.split(' ').at(-1),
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
  await until(`${ROWS}.some((one) => one.ariaSelected === 'true')`);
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

    await run(`${FILES}.click()`);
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

e2eTest('the tree under the keys and the mouse, as a browser has them', async ({ page }) => {
  const { run, until } = await start(page);
  await run(`${FILES}.click()`);
  await until(row('src'));
  const hasKeys = (what: string) => run<boolean>(`document.activeElement === ${what}`);
  // They are in the tree from the start, on its one row that Tab leads to.
  await until(`document.activeElement === ${ROWS}[0]`);
  await run(`${row('src')}.focus()`);
  await pressKey(page, 'ArrowRight');
  await until(row('index.ts'));
  for (const key of 'mon') await pressKey(page, key);
  expect(await hasKeys(row('money.ts'))).toBe(true);
  await pressKey(page, 'Enter');
  await until(`document.querySelector('dialog [data-file] pre')`);
  expect(await hasKeys(row('money.ts'))).toBe(true);
  expect(
    await run<string>(
      `getComputedStyle(document.querySelector('dialog [title^="/"][role="tab"] span:last-child')).fontStyle`,
    ),
  ).toBe('italic');

  // The menu is all in the window, however low the row is, and Escape is for it alone.
  await run(`${row('money.ts')}.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true,
    cancelable: true, clientX: innerWidth - 4, clientY: innerHeight - 4 }))`);
  await until(`document.querySelector('dialog [role="menu"]')?.matches(':popover-open')`);
  await run(`${row('money.ts')}.dispatchEvent(new PointerEvent('pointerup', { bubbles: true }))`);
  const box = await run<{
    readonly right: number;
    readonly bottom: number;
    readonly fits: boolean;
  }>(`(() => {
    const menu = document.querySelector('dialog [role="menu"]');
    const { left, top, right, bottom } = menu.getBoundingClientRect();
    return { right: innerWidth - right, bottom: innerHeight - bottom,
      fits: left >= 0 && top >= 0 && menu.scrollHeight <= menu.clientHeight };
  })()`);
  expect(box.fits).toBe(true);
  expect(Math.min(box.right, box.bottom)).toBeGreaterThanOrEqual(0);
  await pressKey(page, 'Escape');
  await until(`document.querySelector('dialog [role="menu"]') === null`);
  expect(await hasKeys(row('money.ts'))).toBe(true);

  /** F2, which is none of the keys that can be pressed here. */
  const rename = () =>
    run(`document.activeElement.dispatchEvent(new KeyboardEvent('keydown', { key: 'F2',
      bubbles: true, cancelable: true }))`);
  // Another name: what is marked is the name without its ending, and Escape leaves it as it is.
  await rename();
  const field = `document.querySelector('dialog [role="tree"] input')`;
  await until(field);
  expect(
    await run<string>(`${field}.value.slice(${field}.selectionStart, ${field}.selectionEnd)`),
  ).toBe('money');
  await pressKey(page, 'Escape');
  await until(`${field} === null`);
  expect(await hasKeys(row('money.ts'))).toBe(true);
  await rename();
  await until(field);
  for (const key of 'cash') await pressKey(page, key);
  await pressKey(page, 'Enter');
  await until(row('cash.ts'));
  await until(`document.querySelector('dialog [data-file]').ariaLabel.endsWith('/src/cash.ts')`);
  await until(`document.activeElement === ${row('cash.ts')}`);

  // Dropped on a folder it is in there.
  await run(`(() => {
    const dataTransfer = new DataTransfer();
    const fire = (type, on) => on.dispatchEvent(new DragEvent(type, { dataTransfer, bubbles: true, cancelable: true }));
    fire('dragstart', ${row('cash.ts')});
    fire('dragover', ${row('orders')});
    fire('drop', ${row('orders')});
  })()`);
  await until(
    `document.querySelector('dialog [data-file]').ariaLabel.endsWith('/src/orders/cash.ts')`,
  );

  // Hidden, the side leaves the file all the room; it comes back to look for what is marked.
  const side = `document.querySelector('dialog [role="separator"]').checkVisibility()`;
  await pressKey(page, 'Control+b');
  await until(`!${side}`);
  // Until the mark stays: a file that was moved is drawn once more, and nobody marks it before that.
  await until(`(() => {
    if (String(getSelection()) === 'cents') return true;
    const words = document.createTreeWalker(document.querySelector('dialog pre'), NodeFilter.SHOW_TEXT);
    while (!words.nextNode().data.includes('cents'));
    const at = words.currentNode.data.indexOf('cents');
    getSelection().setBaseAndExtent(words.currentNode, at, words.currentNode, at + 5);
  })()`);
  await pressKey(page, 'Control+Shift+f');
  await until(side);
  await until(`document.querySelector('dialog input[data-keys]')?.value === 'cents'`);
  await until(`document.querySelectorAll('dialog mark').length > 1`);
  await pressKey(page, 'ArrowDown');
  await until(`document.querySelector('dialog pre [data-marked]')`);
  expect(await hasKeys(`document.querySelector('dialog input[data-keys]')`)).toBe(true);
});

e2eTest(
  'a question, a menu and a name end with the keys where they were, and no word of Solid',
  async ({ page }) => {
    const { run, until } = await start(page);
    await run(`${FILES}.click()`);
    await until(row('package.json'));
    const asks = `document.querySelectorAll('dialog[open]').length > 1`;
    const menu = async (name: string, does?: string): Promise<void> => {
      await run(`${row(name)}.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true,
      cancelable: true, clientX: 200, clientY: 200 }))`);
      await until(`document.querySelector('[role="menu"]')`);
      if (does !== undefined)
        await run(`[...document.querySelectorAll('[role="menu"] button')]
        .find((one) => one.textContent.startsWith('${does}')).click()`);
    };
    const hasKeys = (name: string) => until(`document.activeElement === ${row(name)}`);
    /** The way out has the keys: Enter presses it, and Escape is the browser's own. */
    const leave = async (key: 'Enter' | 'Escape'): Promise<void> => {
      await until(asks);
      await until(`document.activeElement.closest('footer') !== null`);
      await pressKey(page, key);
      await until(`!(${asks})`);
    };
    await run(`${row('package.json')}.focus()`);
    await pressKey(page, 'Delete');
    await leave('Escape');
    await hasKeys('package.json');
    await pressKey(page, 'Delete');
    await leave('Enter');
    await hasKeys('package.json');
    await menu('src', 'Delete');
    await leave('Enter');
    await hasKeys('src');
    await menu('package.json');
    await pressKey(page, 'Escape');
    await hasKeys('package.json');
    await menu('package.json', 'Rename');
    await until(`document.querySelector('[role="tree"] input')`);
    await pressKey(page, 'Escape');
    await hasKeys('package.json');
    // They were in the field that finds a file: it opens its list whenever it gets them.
    await run(`document.querySelector('dialog input').focus()`);
    await run(`(() => {
    const dataTransfer = new DataTransfer();
    const fire = (type, on) => on.dispatchEvent(new DragEvent(type, { dataTransfer, bubbles: true, cancelable: true }));
    fire('dragstart', ${row('docs')});
    fire('dragover', ${row('bin')});
    fire('drop', ${row('bin')});
  })()`);
    await leave('Enter');
    await hasKeys('package.json');
    const said = (await consoleMessages(page)).map(({ text }) => text);
    expect(said.filter((text) => /\[[A-Z]+(?:_[A-Z]+)+\]/.test(text))).toEqual([]);
  },
);

e2eTest(
  'in a narrow window the arrows walk what was found, and Enter goes to it',
  async ({ page }) => {
    const { run, until } = await start(page);
    await run(`${FILES}.click()`);
    await until(row('src'));
    await setViewport(page, { width: 390, height: 800 });
    const field = `document.querySelector('dialog input[data-keys]')`;
    await run(`[...document.querySelectorAll('dialog [role="tab"]')]
    .find((one) => one.innerText.trim() === 'Search').click()`);
    await until(field);
    await run(`(() => {
    ${field}.focus();
    ${field}.value = 'order';
    ${field}.dispatchEvent(new InputEvent('input', { bubbles: true }));
  })()`);
    await until(`document.querySelectorAll('dialog [role="option"]').length > 2`);
    await pressKey(page, 'ArrowDown');
    await pressKey(page, 'ArrowDown');
    await until(`document.querySelectorAll('dialog [role="option"]')[1].ariaSelected === 'true'`);
    expect(
      await run<boolean>(`document.activeElement === ${field} && ${field}.checkVisibility()`),
    ).toBe(true);
    await pressKey(page, 'Enter');
    await until(`document.querySelector('dialog [data-file]')?.checkVisibility()`);
    await until(`!${field}.checkVisibility()`);
    await setViewport(page, { width: 1280, height: 720 });
    await until(`${field}.checkVisibility()`);
  },
);

e2eTest('a button pressed beside a terminal leaves it the keys', async ({ page }) => {
  const { run, until } = await start(page);
  const TYPED = `document.activeElement?.classList.contains('xterm-helper-textarea')`;
  /** As a browser does it: what goes down on a button gives it the focus, unless the page says no. */
  const click = (button: string, pointerType = 'mouse') =>
    run(`(() => {
      const button = ${button};
      button.dispatchEvent(new PointerEvent('pointerdown', { bubbles: true, pointerType: '${pointerType}' }));
      const down = new MouseEvent('mousedown', { bubbles: true, cancelable: true });
      if (button.dispatchEvent(down)) button.focus();
      button.click();
    })()`);
  const beside = `document.querySelector('button[aria-label^="What changed here"]')`;
  await setViewport(page, { width: 1280, height: 720 });
  await until(beside);
  await until(TYPED);
  await click(beside);
  expect(await run<boolean>(TYPED)).toBe(true);
  await click(beside);
  await click(FILES);
  await until(`document.querySelector('dialog[open] [role="treeitem"]')`);
  await pressKey(page, 'Escape');
  await until(`!document.querySelector('dialog[open]')`);
  await until(TYPED);
  // A finger on the same machine takes them: the keyboard would stay over what it opened.
  await click(beside, 'touch');
  expect(await run<boolean>(TYPED)).toBe(false);
  // By the keyboard the button has the focus, and a letter still goes to the shell, the first one too.
  const at = await run<string>('location.hash');
  await run(`(() => {
    const { send } = WebSocket.prototype;
    window.sent = '';
    WebSocket.prototype.send = function (frame) {
      if (typeof frame !== 'string') window.sent += new TextDecoder().decode(frame.slice(4));
      send.call(this, frame);
    };
  })()`);
  await run(`${beside}.focus()`);
  for (const letter of 'help') await pressKey(page, letter);
  await until(`window.sent === 'help'`);
  expect(await run<boolean>(TYPED)).toBe(true);
  expect(await run<string>('location.hash')).toBe(at);
  // In the window itself a press goes where it always did.
  await click(FILES);
  const find = `document.querySelector('dialog[open] input')`;
  await until(find);
  await run(`${find}.focus()`);
  const first = `document.querySelector('dialog[open] [role="tab"]')`;
  await click(first);
  expect(await run<boolean>(`document.activeElement !== ${find}`)).toBe(true);
});
