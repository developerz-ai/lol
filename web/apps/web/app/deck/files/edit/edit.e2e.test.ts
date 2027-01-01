// A file that is typed in, in a real browser: that the field lies exactly under the painted words, what
// one undo takes back, and that the caret stays in sight. No test without a browser can see any of it.
import { afterAll, allowHost, e2eTest, expect, type PageLike, pressKey } from '@ultimat3/testing';
import { startFake } from '../../../../../../packages/relay/dev/fake-relay';

let relay: ReturnType<typeof startFake> | undefined;
afterAll(() => relay?.stop());

const FIELD = `document.querySelector('dialog textarea')`;
const VIEW = `document.querySelector('dialog [data-file] section')`;

/** The page over the relay of this file, with a file open that differs from the last commit. */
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
  const type = async (text: string): Promise<void> => {
    for (const key of text) await pressKey(page, key);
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
    // Each case has a window nobody was in before: it would open where the last one left it.
    await page.goto('/deck');
    await run(`sessionStorage.removeItem('lol.files')`);
  }
  await until(`document.querySelector('a[href$="/demo2.3"]')`);
  await run(`document.querySelector('a[href$="/demo2.3"]').click()`);
  await until(`document.querySelector('[data-state="live"] .xterm-helper-textarea')`);
  await pressKey(page, 'Alt+Shift+o');
  await until(`document.activeElement.getAttribute('role') === 'combobox'`);
  await type('policy');
  await until(`document.querySelector('dialog [role="option"]')?.title.endsWith('policy.ts')`);
  await pressKey(page, 'Enter');
  await until(`document.activeElement === ${VIEW}`);
  /** With something not saved the browser asks before it leaves the page, and the next case waits. */
  const save = async (): Promise<void> => {
    await pressKey(page, 'Control+s');
    await until(`document.querySelector('dialog [data-file] header').innerText.includes('Saved')`);
  };
  return { run, until, type, save };
};

e2eTest(
  'what is typed lies under what is painted, and is undone as it was typed',
  async ({ page }) => {
    const { run, until, type, save } = await start(page);
    // Its marks: what is not as the last commit has it.
    await until(`document.querySelectorAll('dialog [data-file] li button[data-kind]').length > 0`);
    await pressKey(page, 'e');
    await until(`document.activeElement === ${FIELD}`);
    const lies = await run<Readonly<Record<string, number>>>(`(() => {
    const field = ${FIELD};
    const lines = document.querySelector('dialog pre [data-n] > span');
    const first = document.createRange();
    first.selectNodeContents(lines);
    const [letter] = first.getClientRects();
    const box = field.getBoundingClientRect();
    const all = document.querySelector('dialog pre').getBoundingClientRect();
    return {
      across: box.left - letter.left,
      down: box.top - all.top,
      // As large as its text: nothing in it scrolls by itself.
      over: field.scrollHeight - field.clientHeight + field.scrollWidth - field.clientWidth,
      short: Math.max(0, all.height - box.height),
    };
  })()`);
    for (const by of Object.values(lies)) expect(Math.abs(by)).toBeLessThan(1);

    const before = await run<string>(`${FIELD}.value`);
    await run(`${FIELD}.setSelectionRange(0, 0)`);
    await type('q');
    // The browser ends a step of undo wherever it sees a node go, so none may go with a letter. What
    // the page beside the file does is not ours: the tasks go on.
    await run(`(() => {
      window.gone = [];
      new MutationObserver((all) => {
        for (const { target, removedNodes } of all) window.gone.push(...[...removedNodes].map(() => target.nodeName));
      }).observe(document.querySelector('dialog [data-file]'), { childList: true, subtree: true });
    })()`);
    await type('werty/*uiop');
    expect(
      await run<boolean>(`document.querySelector('dialog pre').textContent === ${FIELD}.value`),
    ).toBe(true);
    expect(await run<readonly string[]>('window.gone')).toEqual([]);
    const undo = async (): Promise<void> => {
      const now = await run<string>(`${FIELD}.value`);
      await pressKey(page, 'Control+z');
      expect(await run<string>(`${FIELD}.value`)).not.toBe(now);
    };
    while ((await run<string>(`${FIELD}.value`)) !== before) await undo();
    // What a key of ours has put in is another.
    await pressKey(page, 'Tab');
    await pressKey(page, 'Enter');
    expect(await run<string>(`${FIELD}.value`)).toBe(`  \n  ${before}`);
    await undo();
    await undo();
    expect(await run<string>(`${FIELD}.value`)).toBe(before);

    // At the end of a long line far down: the caret is brought into sight, and back again.
    await run(`(() => {
    const field = ${FIELD};
    field.value = 'a\\n'.repeat(300) + 'w'.repeat(400) + '\\nend';
    field.dispatchEvent(new InputEvent('input', { bubbles: true }));
    field.setSelectionRange(1000, 1000);
  })()`);
    await type('z');
    const place = () =>
      run<readonly number[]>(`[${VIEW}.scrollTop, ${VIEW}.scrollLeft, ${FIELD}.scrollLeft]`);
    const [down = 0, across = 0, own] = await place();
    expect([down > 3000, across > 1000, own]).toEqual([true, true, 0]);
    await run(`${FIELD}.setSelectionRange(0, 0)`);
    await type('z');
    expect(await place()).toEqual([0, 0, 0]);

    // The search marks in the painted words what the field has.
    await pressKey(page, 'Control+f');
    await until(`document.activeElement.closest('search')`);
    await type('end');
    await until(`CSS.highlights.get('lol-front')?.size === 1`);
    expect(
      await run<string>(`(() => {
      const [{ startContainer, startOffset, endContainer, endOffset }] = CSS.highlights.get('lol-front');
      const range = document.createRange();
      range.setStart(startContainer, startOffset);
      range.setEnd(endContainer, endOffset);
      return range.toString();
    })()`),
    ).toBe('end');
    await pressKey(page, 'Escape');
    expect(
      await run<string>(`${FIELD}.value.slice(${FIELD}.selectionStart, ${FIELD}.selectionEnd)`),
    ).toBe('end');
    await save();
  },
);

e2eTest(
  'a file that was just made is typed in at once, also one that is rendered',
  async ({ page }) => {
    const { run, until, type, save } = await start(page);
    await run(`document.querySelector('dialog button[aria-label^="New file"]').click()`);
    await until(`document.activeElement.nodeName === 'INPUT'`);
    await type('today.md');
    await pressKey(page, 'Enter');
    await until(`document.querySelector('dialog [data-file]').ariaLabel.endsWith('today.md')`);
    await until(`document.activeElement === ${FIELD}`);
    await type('# Hi');
    expect(await run<string>(`${FIELD}.value`)).toBe('# Hi');
    await save();
  },
);

e2eTest('a line far into a large text is in sight, and its end is a key away', async ({ page }) => {
  const { run, until, type } = await start(page);
  /** The numbers of the lines on top and at the bottom of what is in sight. */
  const sight = () =>
    run<readonly number[]>(`(() => {
      const view = ${VIEW};
      const all = [...view.querySelectorAll('pre [data-n]')].flatMap((part) => part.dataset.n.split('\\n'));
      const line = parseFloat(getComputedStyle(view).lineHeight);
      const at = (pixels) => Number(all[Math.min(all.length - 1, Math.floor(pixels / line))]);
      return [at(view.scrollTop), at(view.scrollTop + view.clientHeight)];
    })()`);
  const isShown = (words: string) =>
    until(
      `document.querySelector('dialog [data-file]').innerText.slice(0, 200).includes('${words}')`,
    );
  await pressKey(page, 'Control+p');
  await until(`document.activeElement.getAttribute('role') === 'combobox'`);
  await type('server.log:9100');
  await until(`document.querySelector('dialog [role="option"]')?.title.endsWith('server.log')`);
  await pressKey(page, 'Enter');
  await isShown('Only 256kB of');
  await until(`document.querySelector('dialog pre [data-marked]')`);
  const [top = 0, bottom = 0] = await sight();
  expect([top > 9000 && top < 9100, bottom > 9100 && bottom < 9200]).toEqual([true, true]);
  await pressKey(page, 'Control+End');
  await isShown('Only the last');
  await until(
    `(() => { const v = ${VIEW}; return v.scrollTop + v.clientHeight > v.scrollHeight - 2; })()`,
  );
  expect((await sight())[1]).toBe(12_001);
  await pressKey(page, 'Control+Home');
  await isShown('Only the first');
  await until(`${VIEW}.scrollTop === 0`);
  expect((await sight())[0]).toBe(1);
  // All of it, by the download that the viewers' script puts into the head.
  await run(`(() => {
    const make = URL.createObjectURL;
    URL.createObjectURL = (blob) => ((window.saved = blob), make.call(URL, blob));
  })()`);
  await until(`document.querySelector('dialog [data-file] header button[aria-label="Download"]')`);
  await run(`document.querySelector('dialog [data-file] header [aria-label="Download"]').click()`);
  await until(`window.saved !== undefined`);
  expect(await run<number>(`window.saved.text().then((text) => text.split('\\n').length)`)).toBe(
    12_001,
  );
});

e2eTest('F7 and Ctrl+S are for the open file, also from the list beside it', async ({ page }) => {
  const { run, until, type } = await start(page);
  const open = (): Promise<string> =>
    run<string>(`document.querySelector('dialog [data-file]').ariaLabel.split('/').at(-1)`);
  /** A key the driver has no name for. Answers whether the page kept it from the browser. */
  const walk = (isBack: boolean): Promise<boolean> =>
    run<boolean>(`!document.activeElement.dispatchEvent(new KeyboardEvent('keydown', {
      key: 'F7', shiftKey: ${isBack}, bubbles: true, cancelable: true }))`);
  await pressKey(page, 'e');
  await until(`document.activeElement === ${FIELD}`);
  await type('mine ');
  await pressKey(page, 'Control+Shift+g');
  await until(`document.activeElement.closest('[data-row]')`);
  await pressKey(page, 'Control+s');
  await until(`document.querySelector('dialog [data-file] header').innerText.includes('Saved')`);
  // On to the next file from the last change of this one. While its changes are on their way a press
  // does nothing.
  const walkTo = async (isBack: boolean, isThere: (name: string) => boolean): Promise<void> => {
    for (let presses = 0; presses < 40 && !isThere(await open()); presses += 1) {
      expect(await walk(isBack)).toBe(true);
      await Bun.sleep(50);
    }
    expect(isThere(await open())).toBe(true);
    await until(`document.activeElement.closest('[data-file]')`);
  };
  await walkTo(false, (name) => name !== 'policy.ts');
  await walkTo(true, (name) => name === 'policy.ts');
});
