// The files window in a real browser, over a relay with made-up servers: what depends on how a
// browser lays out lines, which no test without one can see.
import { allowHost, e2eTest, expect } from '@ultimat3/testing';
import { startFake } from '../../../../../packages/relay/dev/fake-relay';

const LINES = 3000;
const WIDE = 400;

e2eTest('a long file keeps its place between Read and Edit, and is all there', async ({ page }) => {
  const relay = startFake({ port: 0, scenario: 'busy', join: false, pace: 0 });
  allowHost(`127.0.0.1:${relay.port}`);
  /** What a test knows is in the script: the page takes a function as it is written. */
  const run = <T>(script: string) => page.evaluate(new Function(`return (${script})`) as () => T);
  const until = async (what: string): Promise<void> => {
    const end = Date.now() + 4_000;
    while (!(await run<boolean>(`Boolean(${what})`).catch(() => false))) {
      if (Date.now() > end) expect.unreachable(`never: ${what}`);
      await Bun.sleep(50);
    }
  };
  const press = (words: string) =>
    run(
      `[...document.querySelectorAll('dialog button')].find((one) => one.textContent.trim().endsWith('${words}')).click()`,
    );
  try {
    await page.goto('/auth/sso/github');
    await until(`location.pathname === '/deck'`);
    await run(`location.hash = '#/join/${encodeURIComponent(`http://127.0.0.1:${relay.port}`)}~x'`);
    await until(`document.body.innerText.includes(':${relay.port}')`);
    await run(`document.querySelector('h2 ~ div button').click()`);
    await until(`document.querySelector('a[href$="/demo2.3"]')`);
    await run(`document.querySelector('a[href$="/demo2.3"]').click()`);
    await until(`document.querySelector('button[aria-label^="Files"]')`);
    await run(`document.querySelector('button[aria-label^="Files"]').click()`);
    await until(`document.querySelector('dialog nav [aria-expanded]')`);
    await press('README.md');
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
  } finally {
    await relay.stop();
  }
});
