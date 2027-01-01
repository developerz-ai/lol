// Each kind of file in a real browser, over a relay with made-up servers: what no test without one
// can see. What is drawn is looked at, and that nothing in a file has run or loaded something.
import { allowHost, e2eTest, expect } from '@ultimat3/testing';
import { startFake } from '../../../../../../packages/relay/dev/fake-relay';

type Page = Parameters<Parameters<typeof e2eTest>[1]>[0]['page'];

/** What opens the files window, in the strip over a terminal. */
/** What can be pressed in the window: its buttons, and the rows of the tree. */
const PRESSED = `[...document.querySelectorAll('dialog button, dialog [role="treeitem"]')]`;
const FILES = `[...document.querySelectorAll('main button')].find((one) => one.innerText.trim() === 'Files')`;
const LOOK = `document.querySelector('dialog section section')`;

/** Whether a cell of a table says this and nothing else. */
const cellOf = (text: string): string =>
  `[...${LOOK}.querySelectorAll('td')].some((one) => one.textContent === ${JSON.stringify(text)})`;

/** The files window with the folder of samples open, and a hand on it. */
const opened = async (page: Page, address: string) => {
  const run = <T>(script: string) => page.evaluate(new Function(`return (${script})`) as () => T);
  const until = async (what: string): Promise<void> => {
    const end = performance.now() + 8_000;
    while (!(await run<boolean>(`Boolean(${what})`).catch(() => false))) {
      if (performance.now() > end) {
        // A viewer that gave up says why, and that is what somebody has to know who reads this.
        const seen = `[${LOOK}?.getAttribute('aria-label'), ${LOOK}?.textContent.slice(0, 300)]`;
        expect.unreachable(`never: ${what}; there is: ${await run<string>(`${seen}.join(': ')`)}`);
      }
      await Bun.sleep(50);
    }
  };
  const press = (words: string) =>
    run(`${PRESSED}.findLast((one) => one.textContent.trim().endsWith('${words}')).click()`);
  await page.goto('/auth/sso/github');
  await until(`location.pathname === '/deck'`);
  // As in production, where what the policy forbids is not only noted: a viewer can work without a
  // fault here and draw nothing there. The scripted relay has no TLS, so that alone is let in.
  await run(`fetch(location.href).then(({ headers }) => {
    window.refused = [];
    document.addEventListener('securitypolicyviolation', ({ disposition, blockedURI, effectiveDirective }) => {
      if (disposition === 'enforce') window.refused.push(effectiveDirective + ' ' + blockedURI);
    });
    const said = headers.get('content-security-policy-report-only') ?? headers.get('content-security-policy');
    const policy = document.createElement('meta');
    policy.httpEquiv = 'Content-Security-Policy';
    policy.content = said.replace('connect-src', 'connect-src ${address} ${address.replace('http', 'ws')}');
    document.head.append(policy);
  })`);
  expect(await run<string>(`fetch('data:,').then(() => 'asked', () => 'refused')`)).toBe('refused');
  await until(`window.refused.length > 0`);
  await run(`window.refused.length = 0`);
  // Whether a kind was read as text is kept in the tab, which these tests share.
  await run(`sessionStorage.removeItem('lol.files.source')`);
  // Another test in this browser had a relay of its own, which is gone but still in the list.
  const links = `[...document.querySelectorAll('a[href$="/demo2.3"]')].map((one) => one.hash)`;
  await run(`location.hash = '#/join/${encodeURIComponent(address)}~x'`);
  await until(`document.querySelector('h2 ~ div button')`);
  const old = JSON.stringify(await run<readonly string[]>(links));
  await run(`document.querySelector('h2 ~ div button').click()`);
  await until(`${links}.some((one) => !${old}.includes(one))`);
  await run(`location.hash = ${links}.find((one) => !${old}.includes(one))`);
  await until(FILES);
  await run(`${FILES}.click()`);
  await until(`document.querySelector('dialog nav [aria-expanded]')`);
  await press('assets');
  await until(`${PRESSED}.some((one) => one.textContent.trim().endsWith('hills.png'))`);
  return {
    run,
    until,
    press,
    named: (name: string) =>
      run(`document.querySelector('dialog button[aria-label="${name}"]').click()`),
    key: (name: string) =>
      run(
        `${LOOK}.dispatchEvent(new KeyboardEvent('keydown', { key: '${name}', bubbles: true, cancelable: true }))`,
      ),
    /** Chooses a sheet of a workbook, or a table of a database. */
    leaf: async (name: string): Promise<void> => {
      const tab = `[...${LOOK}.querySelectorAll('[role="tab"]')].find((one) => one.textContent === '${name}')`;
      await until(tab);
      await run(`${tab}.click()`);
      await until(`${tab}.getAttribute('aria-selected') === 'true'`);
    },
    /** Waits for a cell of a table that says this and nothing else. */
    cell: (text: string) => until(cellOf(text)),
    /** Opens the folders on the way to a file in an archive, and then the file. */
    into: async (path: string): Promise<void> => {
      for (const name of path.split('/')) {
        const entry = `[...${LOOK}.querySelectorAll('button')].find((one) => one.textContent.includes(${JSON.stringify(name)}))`;
        await until(entry);
        await run(`${entry}.getAttribute('aria-expanded') === 'true' || ${entry}.click()`);
      }
    },
    has: (words: string) => until(`${LOOK}.textContent.includes(${JSON.stringify(words)})`),
    /** Waits for it to be among what a screen reader hears: a viewer can say it after it has drawn. */
    hears: (words: string) =>
      until(`${LOOK}.getAttribute('aria-label').includes(${JSON.stringify(words)})`),
    open: async (name: string): Promise<void> => {
      await press(name);
      await until(
        `document.querySelector('dialog section[aria-label$="/${name}"]') && ${LOOK} && !${LOOK}.hasAttribute('aria-busy')`,
      );
    },
    /** What the policy of the page had to stop: the viewers ask for nothing it forbids. */
    refused: async () =>
      // Not the relays of other tests, which are gone and called again and again.
      (await run<readonly string[]>(`window.refused`)).filter((one) => !one.includes(' ws:')),
    /** The files of the scripted server hold scripts and addresses that would leave a mark. */
    isClean: () =>
      run<boolean>(
        `document.documentElement.dataset.ran === undefined && window.ran === undefined && !performance.getEntriesByType('resource').some(({ name }) => name.includes('example.com'))`,
      ),
  };
};

const withFiles = async (
  page: Page,
  look: (it: Awaited<ReturnType<typeof opened>>) => Promise<void>,
): Promise<void> => {
  const relay = startFake({ port: 0, scenario: 'busy', join: false, pace: 0 });
  allowHost(`127.0.0.1:${relay.port}`);
  try {
    await look(await opened(page, `http://127.0.0.1:${relay.port}`));
  } finally {
    await relay.stop();
  }
};

e2eTest('pictures, a PDF and a Word file are drawn, and none of them runs', ({ page }) =>
  withFiles(page, async (it) => {
    const { run, until, press, named, key, has, hears, open, isClean, refused } = it;
    // Nothing of the viewers is on the page before somebody opens such a file.
    expect(
      await run<boolean>(
        `performance.getEntriesByType('resource').some(({ name }) => name.includes('/deck/files/look'))`,
      ),
    ).toBe(false);
    await open('hills.png');
    await hears('Picture hills.png, 960 × 600 · 33kB');
    const size = `Math.round(${LOOK}.querySelector('img').getBoundingClientRect().width)`;
    const fitted = await run<number>(size);
    const share = `${LOOK}.querySelector('button[title="Show all of it"]').textContent`;
    const before = await run<string>(share);
    await named('Larger');
    expect(await run<number>(size)).toBe(Math.round(fitted * 1.5));
    expect(await run<string>(share)).not.toBe(before);
    await key('0');
    expect(await run<number>(size)).toBe(fitted);

    await open('orders.svg');
    await hears('240 × 160');
    await press('Source');
    await until(`document.querySelector('dialog pre')?.textContent.includes('<svg')`);

    await open('guide.md');
    await until(`${LOOK}.querySelector('img')?.naturalWidth === 240`);
    await has('<script>ran = true</script>');
    // What is saved in its source is what is rendered then.
    await press('Source');
    await until(`document.querySelector('dialog pre')?.textContent.includes('# Refunds')`);
    await press('Edit');
    await run(`(() => {
      const field = document.querySelector('dialog textarea');
      field.value = field.value.replace('# Refunds', '# Money back');
      field.dispatchEvent(new InputEvent('input', { bubbles: true }));
    })()`);
    await press('Save');
    await until(`document.querySelector('dialog [role="status"]')?.textContent === 'Saved'`);
    await press('Rendered');
    await until(`${LOOK}.querySelector('h3')?.textContent === 'Money back'`);
    await run(
      `[...${LOOK}.querySelectorAll('a')].find((one) => one.textContent === 'code').click()`,
    );
    await until(`document.querySelector('dialog section[aria-label$="/src/refund.ts"] pre')`);

    await open('report.pdf');
    await until(`${LOOK}.querySelector('canvas')`);
    await until(`${LOOK}.textContent.includes('1. Orders that were sent back')`);
    expect(await run<number>(`${LOOK}.querySelectorAll('canvas').length`)).toBeLessThan(5);
    await hears('Page 1 of 5');
    // The one to the net and the one to a page; one that runs a script is none.
    expect(await run<number>(`${LOOK}.querySelectorAll('canvas ~ button').length`)).toBe(2);
    await named('https://example.com/orders');
    await until(
      `${LOOK}.querySelector('a[href="https://example.com/orders"]')?.rel.includes('noopener')`,
    );
    await press('Stay here');
    await key('End');
    await until(`${LOOK}.getAttribute('aria-label').includes('Page 5 of 5')`);
    await until(`${LOOK}.textContent.includes('Report, page 5')`);
    // What is far away has given its picture back.
    await until(`!${LOOK}.textContent.includes('Report, page 1')`);

    await open('refunds.docx');
    const paper = `[...${LOOK}.querySelectorAll('div')].find((one) => one.shadowRoot).shadowRoot`;
    const count = (what: string) => run<number>(`${paper}.querySelectorAll('${what}').length`);
    expect(await run<string>(`${paper}.textContent`)).toContain('Refunds in the first quarter');
    expect([await count('td'), await count('img')]).toEqual([12, 1]);
    // It comes after its box, from the file itself.
    await until(`${paper}.querySelector('img').naturalWidth === 960`);
    expect(await count('script, iframe, object, form, [href], [onclick]')).toBe(0);
    expect(await isClean()).toBe(true);
    expect(await refused()).toEqual([]);
  }),
);

e2eTest('a model turns, a film goes to its end, and what is left is said', ({ page }) =>
  withFiles(page, async ({ run, until, has, hears, open, isClean, refused }) => {
    // A machine without a graphics card says so; whoever has one sees how much there is.
    const hasGraphics = await run<boolean>(
      `document.createElement('canvas').getContext('webgl2') !== null`,
    );
    for (const model of ['ring.gltf', 'ring in one.gltf', 'ring.stl', 'scan.ply']) {
      await open(model);
      await (hasGraphics
        ? hears(model === 'scan.ply' ? 'points' : 'triangles')
        : has('no 3D graphics'));
    }
    expect(await run<number>(`document.querySelectorAll('dialog canvas').length`)).toBeLessThan(2);

    await open('clip.mp4');
    await hears('480 × 270 · 8s');
    const film = `${LOOK}.querySelector('video')`;
    // Through the service worker: no file is loaded as a whole.
    expect(await run<string>(`${film}.currentSrc`)).toContain('/deck/files/look/play/');
    await run(`${film}.currentTime = 6`);
    await until(`${film}.readyState >= 2 && !${film}.seeking && ${film}.currentTime === 6`);
    await open('notes.wav');
    await hears('3s');

    await open('ring parts.bin');
    await has('cannot be shown');
    expect(await isClean()).toBe(true);
    expect(await refused()).toEqual([]);
  }),
);

e2eTest('a file that means no good stays in its place, and the page goes on', ({ page }) =>
  withFiles(page, async ({ run, until, has, hears, open, isClean, refused }) => {
    // The font of this one is called as a rule that lays its page over the whole window.
    await open('over all.docx');
    const paper = `[...${LOOK}.querySelectorAll('div')].find((one) => one.shadowRoot)`;
    expect(await run<string>(`${paper}.shadowRoot.textContent`)).toContain('Sign in at');
    expect(
      await run<string>(
        `(({ position, zIndex }) => position + ' ' + zIndex)(getComputedStyle(${paper}))`,
      ),
    ).toBe('static auto');
    // Whatever is said in there, it reaches no further than the part of the window that scrolls it.
    await run(`${paper}.style.cssText = 'position: fixed; inset: 0; z-index: 999'`);
    expect(
      await run<boolean>(`(() => {
        const button = document.querySelector('dialog section[aria-label$="/over all.docx"] header button[aria-label="Download"]');
        const { left, top, width, height } = button.getBoundingClientRect();
        return button.contains(document.elementFromPoint(left + width / 2, top + height / 2));
      })()`),
    ).toBe(true);

    // A square drawn a billion times.
    const began = performance.now();
    await open('again.svg');
    await has('would stand still');
    expect(performance.now() - began).toBeLessThan(5_000);
    await run(`(() => {
      const source = [...document.querySelectorAll('dialog button')].find((one) => one.textContent === 'Source');
      source.focus();
      source.click();
    })()`);
    await until(`document.activeElement?.querySelector('pre')?.textContent.includes('<use')`);

    // Text that is called a picture.
    await run(
      `${PRESSED}.findLast((one) => one.textContent.trim().endsWith('pointer.png')).click()`,
    );
    await until(
      `document.querySelector('dialog section[aria-label$="/pointer.png"] pre')?.textContent.includes('git-lfs')`,
    );
    await open('hills.png');
    await hears('960 × 600');
    expect(await isClean()).toBe(true);
    expect(await refused()).toEqual([]);
  }),
);

e2eTest('tables: the last row, another sheet, and the rows beside a database', ({ page }) =>
  withFiles(page, async (it) => {
    const { run, until, press, key, open, leaf, cell, has, hears, isClean, refused } = it;
    await open('orders.csv');
    await hears('Table orders.csv, 5,000 rows × 8 columns');
    await cell('Mug, blue');
    expect(await run<boolean>(cellOf('6000'))).toBe(false);
    await key('End');
    await cell('6000');
    // The first ones are gone from the page: only what is in sight is on it.
    expect(await run<number>(`${LOOK}.querySelectorAll('tr').length`)).toBeLessThan(500);

    await open('budget.xlsx');
    await hears('Table budget.xlsx');
    // Money, a share, a day, two letters of XML, and what a formula has given.
    for (const text of ['48,000.00 €', '62.5%', '2026-03-28', 'Shop & web', '127,700.00 €']) {
      await cell(text);
    }
    await leaf('Spending');
    await cell('Boxes, no. 1');

    await open('stock.ods');
    await hears('5 rows × 5 columns');
    for (const text of ['0,45 €', '18,75 %', '04.03.2026', 'Boxes, large']) await cell(text);
    await leaf('Shelves');
    await hears('24 rows');

    await open('sales.parquet');
    await hears('1,200 rows × 6 columns');
    for (const text of ['2026-03-01 01:00:00Z', 'Paris', '19.99']) await cell(text);
    await has('Not shown here: tags');
    await leaf('Columns');
    for (const text of ['decimal(9, 2)', 'list<string>', 'gzip']) await cell(text);

    await open('app.sqlite');
    await hears('Database app.sqlite');
    // These rows stand only in the file beside it.
    await leaf('refunds');
    await hears('37 rows');
    await key('End');
    await cell('Sent back a minute ago');
    await leaf('orders');
    await hears('20,003 rows');
    await key('End');
    await cell('20003');
    // Written there as well, and never finished.
    expect(await run<boolean>(cellOf('20004'))).toBe(false);

    // Last, for this tab reads tables as text from here on.
    await open('orders.csv');
    await press('Source');
    await until(
      `document.querySelector('dialog pre')?.textContent.includes('order,day,city,item')`,
    );
    expect(await isClean()).toBe(true);
    expect(await refused()).toEqual([]);
  }),
);

e2eTest('a notebook is read with its picture, and a font is used', ({ page }) =>
  withFiles(page, async (it) => {
    const { run, until, press, open, cell, has, hears, isClean, refused } = it;
    await open('training.ipynb');
    await hears('Notebook training.ipynb');
    await until(
      `[...${LOOK}.querySelectorAll('li')].some((one) => one.textContent === 'who packed it')`,
    );
    // Code, what it printed, and an error without the signs of its colours.
    for (const words of ['pd.read_csv("orders.csv")', 'step 2: loss 0.287', 'KeyError: 99999']) {
      await has(words);
    }
    expect(await run<boolean>(`/\\[0;3[12]m/.test(${LOOK}.textContent)`)).toBe(false);
    await cell('Leipzig');
    await run(`${LOOK}.querySelector('img').scrollIntoView()`);
    await until(`${LOOK}.querySelector('img')?.naturalWidth === 480`);
    await press('Source');
    await until(`document.querySelector('dialog pre')?.textContent.includes('"cell_type"')`);

    const fonts = `[...document.fonts].map(({ family }) => family.replaceAll('"', ''))`;
    const before = await run<readonly string[]>(fonts);
    await open('brand.ttf');
    await hears('Font brand.ttf');
    const added = (await run<readonly string[]>(fonts)).filter((name) => !before.includes(name));
    // Its letters are wider than those of any other font here: what is written in it is drawn with it.
    const [mine = 0, other = 0] = await run<readonly number[]>(`(() => {
      const words = [...${LOOK}.querySelectorAll('*')].find(
        (one) =>
          one.firstChild?.nodeType === Node.TEXT_NODE &&
          ${JSON.stringify(added)}.includes(
            getComputedStyle(one).fontFamily.split(',')[0].replaceAll('"', ''),
          ),
      );
      const wide = (family) => {
        Object.assign(words.style, { whiteSpace: 'nowrap', fontFamily: family });
        const range = document.createRange();
        range.selectNodeContents(words);
        return range.getBoundingClientRect().width;
      };
      return [wide(getComputedStyle(words).fontFamily), wide('sans-serif')];
    })()`);
    expect(other).toBeGreaterThan(0);
    expect(mine).toBeGreaterThan(other * 1.1);
    // It goes with its window.
    await open('hills.png');
    expect(await run<readonly string[]>(fonts)).toEqual(before);
    expect(await isClean()).toBe(true);
    expect(await refused()).toEqual([]);
  }),
);

e2eTest('an archive opens down to a file, and back', ({ page }) =>
  withFiles(page, async ({ until, press, open, into, has, hears, isClean, refused }) => {
    await open('release.tar.gz');
    await hears('Archive release.tar.gz, 6 files');
    await into('shop-1.4.0/docs/guide/refunds.md');
    await has('A refund is final.');
    await press('Back to the list');
    // The keys are where they were.
    await until(`document.activeElement?.textContent.includes('refunds.md')`);
    await into('shop-1.4.0/assets/hills.png');
    await until(`${LOOK}.querySelector('img')?.naturalWidth === 240`);

    await open('plugin.zip');
    await into('src/lib/money.js');
    await has('toFixed(2)');
    expect(await isClean()).toBe(true);
    expect(await refused()).toEqual([]);
  }),
);

e2eTest('markup in cells, outputs and names is text wherever it stands', ({ page }) =>
  withFiles(page, async (it) => {
    const { run, until, press, open, leaf, cell, into, has, isClean, refused } = it;
    const SCRIPT = '<script>ran = true</script>';
    const IMAGE = '<img src="https://example.com/who-looks.png" onerror="ran = true">';
    /** Elements that only the file could have brought. */
    const brought = () =>
      run<number>(
        `${LOOK}.querySelectorAll('script, iframe, style, object, [onclick], [onerror], img[src*="example.com"], a[href^="javascript:"]').length`,
      );
    await open('formulas.csv');
    await cell(`=cmd|' /C calc'!A0`);
    await cell(IMAGE);
    // Without the sign that turns the reading direction: with it this is read as a picture.
    await cell('photognp.exe');
    expect(await brought()).toBe(0);

    await open('markup.xlsx');
    await cell(SCRIPT);
    await leaf('Second');
    await cell(IMAGE);
    expect(await brought()).toBe(0);

    await open('names.sqlite');
    await cell(SCRIPT);
    await leaf('second');
    await cell(IMAGE);
    expect(await brought()).toBe(0);

    await open('outputs.ipynb');
    await has('One cell in words');
    await has(SCRIPT);
    // A drawing is drawn, and what is in it to run does not.
    await until(`[...${LOOK}.querySelectorAll('img')].some((one) => one.naturalWidth === 240)`);
    expect(await brought()).toBe(0);

    await open('climbs.zip');
    await has('photognp.exe');
    await into('__proto__/ran.txt');
    await until(`${LOOK}.querySelector('pre')?.textContent.trim() === 'ran'`);
    await press('Back to the list');
    await into('orders.svg');
    await has('top.ran = true');
    expect(await brought()).toBe(0);
    expect(await isClean()).toBe(true);
    expect(await refused()).toEqual([]);
  }),
);
