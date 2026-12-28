// Each kind of file in a real browser, over a relay with made-up servers: what no test without one
// can see. What is drawn is looked at, and that nothing in a file has run or loaded something.
import { allowHost, e2eTest, expect } from '@ultimat3/testing';
import { startFake } from '../../../../../../packages/relay/dev/fake-relay';

type Page = Parameters<Parameters<typeof e2eTest>[1]>[0]['page'];

const LOOK = `document.querySelector('dialog section section')`;

/** The files window with the folder of samples open, and a hand on it. */
const opened = async (page: Page, address: string) => {
  const run = <T>(script: string) => page.evaluate(new Function(`return (${script})`) as () => T);
  const until = async (what: string): Promise<void> => {
    const end = performance.now() + 8_000;
    while (!(await run<boolean>(`Boolean(${what})`).catch(() => false))) {
      if (performance.now() > end) expect.unreachable(`never: ${what}`);
      await Bun.sleep(50);
    }
  };
  const press = (words: string) =>
    run(
      `[...document.querySelectorAll('dialog button')].findLast((one) => one.textContent.trim().endsWith('${words}')).click()`,
    );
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
  await until(`document.querySelector('button[aria-label^="Files"]')`);
  await run(`document.querySelector('button[aria-label^="Files"]').click()`);
  await until(`document.querySelector('dialog nav [aria-expanded]')`);
  await press('assets');
  await until(
    `[...document.querySelectorAll('dialog button')].some((one) => one.textContent.trim().endsWith('hills.png'))`,
  );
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
    /** What a screen reader hears of it. */
    heard: () => run<string>(`${LOOK}.getAttribute('aria-label')`),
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
    const { run, until, press, named, key, heard, open, isClean, refused } = it;
    // Nothing of the viewers is on the page before somebody opens such a file.
    expect(
      await run<boolean>(
        `performance.getEntriesByType('resource').some(({ name }) => name.includes('/deck/files/look'))`,
      ),
    ).toBe(false);
    await open('hills.png');
    expect(await heard()).toBe('Picture hills.png, 960 × 600 · 33kB');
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
    expect(await heard()).toContain('240 × 160');
    await press('Source');
    await until(`document.querySelector('dialog pre')?.textContent.includes('<svg')`);

    await open('guide.md');
    await until(`${LOOK}.querySelector('img')?.naturalWidth === 240`);
    expect(await run<string>(`${LOOK}.textContent`)).toContain('<script>ran = true</script>');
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
    expect(await heard()).toContain('Page 1 of 5');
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
  withFiles(page, async ({ run, until, heard, open, isClean, refused }) => {
    // A machine without a graphics card says so; whoever has one sees how much there is.
    const hasGraphics = await run<boolean>(
      `document.createElement('canvas').getContext('webgl2') !== null`,
    );
    for (const model of ['ring.gltf', 'ring in one.gltf', 'ring.stl', 'scan.ply']) {
      await open(model);
      if (hasGraphics) expect(await heard()).toMatch(/triangles|points/);
      else expect(await run<string>(`${LOOK}.textContent`)).toContain('no 3D graphics');
    }
    expect(await run<number>(`document.querySelectorAll('dialog canvas').length`)).toBeLessThan(2);

    await open('clip.mp4');
    expect(await heard()).toContain('480 × 270 · 8s');
    const film = `${LOOK}.querySelector('video')`;
    // Through the service worker: no file is loaded as a whole.
    expect(await run<string>(`${film}.currentSrc`)).toContain('/deck/files/look/play/');
    await run(`${film}.currentTime = 6`);
    await until(`${film}.readyState >= 2 && !${film}.seeking && ${film}.currentTime === 6`);
    await open('notes.wav');
    expect(await heard()).toContain('3s');

    await open('ring parts.bin');
    expect(await run<string>(`${LOOK}.textContent`)).toContain('cannot be shown');
    expect(await isClean()).toBe(true);
    expect(await refused()).toEqual([]);
  }),
);

e2eTest('a file that means no good stays in its place, and the page goes on', ({ page }) =>
  withFiles(page, async ({ run, until, heard, open, isClean, refused }) => {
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
    expect(await run<string>(`${LOOK}.textContent`)).toContain('would stand still');
    expect(performance.now() - began).toBeLessThan(5_000);
    await run(`(() => {
      const source = [...document.querySelectorAll('dialog button')].find((one) => one.textContent === 'Source');
      source.focus();
      source.click();
    })()`);
    await until(`document.activeElement?.querySelector('pre')?.textContent.includes('<use')`);

    // Text that is called a picture.
    await run(
      `[...document.querySelectorAll('dialog button')].findLast((one) => one.textContent.trim().endsWith('pointer.png')).click()`,
    );
    await until(
      `document.querySelector('dialog section[aria-label$="/pointer.png"] pre')?.textContent.includes('git-lfs')`,
    );
    await open('hills.png');
    expect(await heard()).toContain('960 × 600');
    expect(await isClean()).toBe(true);
    expect(await refused()).toEqual([]);
  }),
);
