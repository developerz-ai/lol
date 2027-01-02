// The task's page as a browser runs it: the real components over a made-up deck.
import { expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';
import { BESIDE, ROOMY } from '../parts/media';
import { agent, at, call, result, words } from './sample';

const FIELD = 'main textarea';
const later = 1_766_660_000_000;

describeStage('task-works', (it) => {
  test('what needs somebody is said to who does not see it, and the log is not', async () => {
    const said = () =>
      it
        .page()
        .all('main p[role="status"]')
        .map((each) => each.textContent)
        .join();
    await it.until(() => it.page().find('main p[role="status"]') !== null);
    expect(said()).toBe('');
    const name = it.stage().deck.session('home/1')?.name ?? '';
    for (const [state, word] of [
      ['asking', 'asks you'],
      ['blocked', 'stuck'],
      ['done', 'done'],
    ] as const) {
      it.stage().set('home/1', { state });
      await it.settle();
      expect(said()).toBe(`${name}: ${word}`);
      it.stage().set('home/1', { state: 'working' });
      await it.settle();
      expect(said()).toBe('');
    }
  });

  test('shows what was asked, said and done, and what lol does now', async () => {
    await it.until(() => it.text('main').includes('Runs bunx tsc'));
    const text = it.text('main');
    expect(text).toContain('goalThe cart total is wrong with a voucher');
    expect(text).toContain('Read 3 files, searched the code, ran the tests');
    // What failed is in sight without a tap.
    expect(text).toContain('Ran bun test tests/voucher.test.tsexit 1');
    expect(text).toContain('worker:src/ordersdone · 3 steps');
    expect(text).toContain('openrouter did not answer for 1s (503).');
    expect(text).toContain('Shortened its memory from 182K to 41K tokens.');
    expect(text).toContain('57%21m leftbox-1 · ~$3.10 · glm-5.4');
    // An agent's own words are its own.
    expect(text).not.toContain('The job reads first');
  });

  test('a burst opens to its calls, and a call to what it was given', async () => {
    await it.press('Read 3 files, searched the code, ran the tests');
    expect(it.text('main')).toContain('Searched for shipping');
    await it.press('Searched for shipping');
    expect(it.text('main')).toContain('pattern: shipping');
    // What the relay says every second does not begin the page anew.
    it.stage().set('home/1', { percent: 58, tokens: 850_000 });
    await it.settle();
    expect(it.text('main')).toContain('58%');
    expect(it.text('main')).toContain('pattern: shipping');
    await it.press('Read 3 files, searched the code, ran the tests');
    expect(it.text('main')).not.toContain('Searched for shipping');
    await it.press('Edited 3 files, ran the tests 2 times, read 1 file');
    await it.press('Edited src/cart/total.ts');
    expect(it.text('main')).toContain(
      '-   return voucher ? sum - voucher.amount + shipping : sum;',
    );
    expect(it.text('main')).toContain('+   return voucher ? sum - voucher.amount : sum;');
  });

  test('a link in what lol wrote says where it leads; held with a key it is the browser’s', async () => {
    const href = 'https://example.com/run/7';
    const text = `The log is [here](${href}), and [there](file:///etc).`;
    it.stage().push('home/1', at([words(text)], it.stage().deck.now()));
    await it.until(() => it.page().find(`main a[href="${href}"]`) !== null);
    const link = it.page().find(`main a[href="${href}"]`);
    if (link === null) expect.unreachable('no link');
    let kept = 0;
    const click = async (held: object): Promise<void> => {
      it.page().fire(link, 'click', { preventDefault: () => (kept += 1), ...held });
      await it.settle();
    };
    for (const held of [{ ctrlKey: true }, { metaKey: true }, { shiftKey: true }]) {
      await click(held);
    }
    expect([kept, it.stage().nav.sheet()]).toEqual([0, undefined]);
    await click({});
    expect([kept, it.stage().nav.sheet()]).toEqual([1, { name: 'link', href }]);
    await it.until(() => it.page().find('dialog') !== null);
    expect(it.text('dialog')).toContain('Open example.com?');
    it.stage().nav.close();
    await it.settle();
  });

  test('an agent opens to its own words and calls', async () => {
    await it.press('worker:src/orders');
    expect(it.text('main')).toContain('The job reads first and locks after it.');
    expect(it.text('main')).toContain('glm-5.4 · 10K tokens · src/orders/**, tests/orders.test.ts');
    await it.press('worker:src/orders');
  });

  test('the item it works at is in sight, the rest a tap away', async () => {
    await it.press('The invoice keeps the price of its day');
    const sheet = it.text('dialog');
    expect(sheet).toContain('Goal');
    expect(sheet).toContain('To do4 of 7');
    expect(sheet).toContain('#12cart: shipping counts oncemerged');
    expect(sheet).toContain('worker:src/ui');
    expect(sheet).toContain('box-1');
    expect(it.page().find('dialog a[href="https://github.com/acme/shop/pull/12"]')).not.toBeNull();
    await it.press('Close');
  });

  test('more words, calls and agents come in where they belong', async () => {
    const stage = it.stage();
    stage.push('home/1', at([result('e2', true, 'exit=0 (3100 ms)'), words('Two are ')], later));
    await it.settle();
    expect(it.text('main')).toContain('Read 1 file, ran the checks');
    stage.push('home/1', at([words('left.')], later));
    await it.settle();
    expect(it.text('main')).toContain('Two are left.');
    expect(it.text('main')).toContain('Writes');
    stage.push('home/1', at([call('z', 'bash', { command: 'bun run e2e' })], later));
    stage.tick(5000);
    await it.settle();
    expect(it.text('main')).toContain('Runs bun run e2e5s');
    stage.push('home/1', at([result('z'), agent('explore:1', 'start')], later));
    await it.settle();
    expect(it.text('main')).toContain('explore:1starts');
    expect(it.text('main')).toContain('Waits for 2 agents');
  });

  test('Stop and Escape stop it, and Escape in a list or a sheet does not', async () => {
    const hasKeys = () => (document.activeElement as unknown) === it.page().find(FIELD);
    // On a phone the keyboard would come up over what one reads.
    it.media.add('(pointer: coarse)');
    await it.press('Stop');
    expect(hasKeys()).toBe(false);
    it.media.delete('(pointer: coarse)');
    await it.press('Stop');
    // The button goes with the work, and what is typed next is for lol: not `t` for a terminal.
    expect(hasKeys()).toBe(true);
    const stopped = it.asked('session.esc').length;
    await it.type(FIELD, '/');
    expect(it.text('div[role="listbox"]')).toContain('/goalwork until it is done');
    expect(await it.key(FIELD, 'Escape')).toBe(true);
    expect(it.page().find('div[role="listbox"]')).toBeNull();
    // Nor one that gives up a word an input method puts together.
    await it.key(FIELD, 'Escape', { isComposing: true });
    expect(it.asked('session.esc')).toHaveLength(stopped);
    await it.key(FIELD, 'Escape');
    expect(it.asked('session.esc')).toHaveLength(stopped + 1);
  });

  test('what lol drew in columns stays in columns, and a long one is cut', async () => {
    const text = `\n${Array.from({ length: 30 }, (_, row) => `main   ${row}K`).join('\n')}\n`;
    const columns = (): string => it.page().all('main pre').at(-1)?.textContent ?? '';
    it.stage().push('home/1', at([{ t: 'notice', text }], later));
    await it.settle();
    expect(columns()).toStartWith('main   0K\nmain   1K');
    expect(columns()).not.toContain('main   29K');
    await it.press('6 more lines');
    expect(columns()).toContain('main   29K');
  });

  test('what is wider than the page is reached by the keys, and says what it is', async () => {
    it.stage().push('home/1', at([words('\n\n```ts\nconst a = 1;\n```\n')], later));
    await it.until(() => it.text('main').includes('const a = 1;'));
    const reached = it
      .page()
      .all('main [tabindex="0"]')
      .filter((one) => ['pre', 'div'].includes(one.tagName.toLowerCase()));
    const said = reached.map(
      (one) => `${one.getAttribute('role')} ${one.getAttribute('aria-label')}`,
    );
    expect(new Set(said)).toEqual(
      new Set(['group Table', 'group Code', 'group What it was given']),
    );
  });

  test('the task header offers close directly and cancelling leaves work running', async () => {
    expect(it.page().find('main header button[aria-label="Close the task"]')).not.toBeNull();
    await it.press('Close the task');
    expect(it.text('dialog')).toContain('lol is still working.');
    await it.press('Keep it');
    expect(it.asked('session.close')).toEqual([]);
    expect(it.page().find('dialog[open]')).toBeNull();
  });

  test('closing one that works asks first', async () => {
    await it.pick('More for this task', 'Close');
    expect(it.text('dialog')).toContain('lol is still working.');
    expect(it.asked('session.close')).toEqual([]);
    await it.press('Close the task');
    expect(it.asked('session.close')).toEqual([{ session: 'home/1' }]);
    await it.arrives({ at: 'box', box: 'home/box-1' });
  });
});

describeStage('task-asks', (it) => {
  test('its questions stand with the time that is left and lol’s own pick', async () => {
    await it.until(() => it.text('main').includes('lol asks 2 things'));
    expect(it.text('main')).toContain('It takes the chosen answers in 42s.');
    expect(it.text('main')).toContain("GitHub Pageslol's pick");
    it.stage().tick(41_000);
    await it.settle();
    expect(it.text('main')).toContain('in 1s.');
    it.stage().tick(5000);
    await it.settle();
    expect(it.text('main')).toContain('It goes on with them now.');
  });

  test('of several each is chosen, and one button answers; a refusal is told', async () => {
    await it.press('Netlify');
    expect(it.button('Netlify')?.getAttribute('aria-pressed')).toBe('true');
    expect(it.asked('session.answer')).toEqual([]);
    it.stage().answer('session.answer', () => {
      throw it.stage().refuse({ code: 'invalid', message: 'No question waits.' });
    });
    await it.press('Answer');
    expect(it.asked('session.answer')).toEqual([{ session: 'home/2', picks: [1, 0] }]);
    expect(it.text()).toContain('No question waits.');
  });

  test('of one a tap is the answer', async () => {
    it.stage().set('home/2', {
      ask: { questions: [{ q: 'Keep the old addresses?', options: ['Yes', 'No'] }], until: null },
    });
    it.stage().answer('session.answer', ({ session }) => {
      it.stage().set(session, { state: 'working', ask: null });
      return null;
    });
    await it.settle();
    expect(it.text('main')).toContain('lol asks before it starts');
    expect(it.text('main')).toContain('It waits for you.');
    await it.press('No');
    expect(it.asked('session.answer').at(-1)).toEqual({ session: 'home/2', picks: [1] });
    expect(it.text('main')).not.toContain('Keep the old addresses?');
  });
});

describeStage('task-done', (it) => {
  test('the report is there once, with what was checked and what it cost', async () => {
    await it.until(() => it.text('main').includes('Done in 41m'));
    const text = it.text('main');
    expect(text.split('The cart total, the double orders').length).toBe(2);
    expect(text).toContain('$6.10 · 1.2M tokens');
    expect(text).toContain('#14checkout: tax by rateopen');
    expect(text).toContain('Checkedbun run verifybun test tests/orders.test.ts');
    expect(text).toContain('Not knownbun run e2e: not run');
    expect(text).toContain('Measuredbun test 34 s → 31 s');
    expect(text).not.toContain('Failed');
  });

  test('New task here clears it, and what stands in the field is for a goal', async () => {
    await it.type(FIELD, 'the refunds');
    await it.press('Message');
    await it.press('New task here');
    expect(it.asked('session.reset')).toEqual([{ session: 'home/3' }]);
    expect(it.button('Goal')?.getAttribute('aria-pressed')).toBe('true');
    expect((it.page().find(FIELD) as { value?: string } | null)?.value).toBe('the refunds');
    expect(it.kept.get('lol.draft.home/3')).toBe('{"text":"the refunds","as":"goal"}');
    await it.press('Send');
    expect(it.asked('session.say')).toEqual([{ session: 'home/3', text: '/goal the refunds' }]);
  });

  test('a message is one tap away', async () => {
    it.stage().set('home/3', { state: 'done' });
    await it.settle();
    await it.press('Message');
    expect(it.text('main')).toContain('lol answers and stops.');
    await it.type(FIELD, 'why the lock?');
    await it.press('Send');
    expect(it.asked('session.say').at(-1)).toEqual({ session: 'home/3', text: 'why the lock?' });
  });

  test('who went on while it is cleared or closed is not called back', async () => {
    it.stage().set('home/3', { state: 'done' });
    for (const [name, words] of [
      ['session.reset', 'New task here'],
      ['session.close', 'Close'],
    ] as const) {
      let answer = (): void => undefined;
      it.stage().answer(
        name,
        () =>
          new Promise((done) => {
            answer = () => done(null);
          }),
      );
      it.stage().nav.go({ at: 'session', session: 'home/3' });
      await it.until(() => it.text('main h1') === 'acme/api');
      await it.pick('More for this task', words);
      it.stage().nav.go({ at: 'session', session: 'home/4' });
      await it.until(() => it.text('main').includes('Needs you'));
      answer();
      await it.settle();
      expect(it.stage().nav.place()).toEqual({ at: 'session', session: 'home/4' });
    }
    it.stage().answer('session.close', it.stage().usual('session.close'));
    it.stage().nav.go({ at: 'session', session: 'home/3' });
    await it.settle();
  });

  test('closing one that is done asks nothing', async () => {
    it.stage().set('home/3', { state: 'done' });
    await it.settle();
    const before = it.asked('session.close').length;
    await it.pick('More for this task', 'Close');
    expect(it.asked('session.close').slice(before)).toEqual([{ session: 'home/3' }]);
  });
});

describeStage('task-blocked', (it) => {
  test('says why, and one button goes on', async () => {
    await it.until(() => it.text('main').includes('Needs you'));
    expect(it.text('main').split('402, no credit left')).toHaveLength(2);
    await it.press('Go on');
    expect(it.asked('session.say')).toEqual([{ session: 'home/4', text: 'go on' }]);
  });

  test('one that stopped without a report says so all the same', async () => {
    it.stage().set('home/4', { state: 'paused', reason: 'Esc' });
    await it.settle();
    expect(it.text('main')).toContain('PausedEsc');
    it.stage().set('home/4', { state: 'stopped', reason: 'a cap was reached' });
    await it.settle();
    expect(it.text('main')).toContain('Stoppeda cap was reached');
    it.stage().set('home/4', { state: 'blocked', reason: 'the key was refused' });
    await it.settle();
    expect(it.text('main')).toContain('Needs youthe key was refused');
  });
});

describeStage('task-queued', (it) => {
  test('names its place, who works there, and what starting now means', async () => {
    await it.until(() => it.text('main').includes('Waits for a place on box-2'));
    expect(it.text('main')).toContain('It is the next one and starts by itself.');
    expect(it.text('main')).toContain('box-2 takes 2 tasks at a time.');
    expect(it.text('main')).toContain('acme/docs');
    expect(it.page().find(FIELD)).toBeNull();
    await it.press('Start it now, as the 3rd task on box-2');
    expect(it.asked('session.resume')).toEqual([{ session: 'home/5' }]);
    expect(it.text('main')).toContain('lol starts on box-2');
  });

  test('one that is dropped is asked about in its own words', async () => {
    it.stage().set('home/5', { state: 'queued' });
    await it.settle();
    await it.press('Take it out of the line');
    expect(it.text('dialog')).toContain('It has not started yet and leaves the line.');
    await it.press('Keep it');
    expect(it.asked('session.close')).toEqual([]);
  });
});

describeStage('task-ended', (it) => {
  test('says why it is gone and goes on where it was', async () => {
    await it.until(() => it.text('main').includes('lol is not running any more'));
    expect(it.text('main')).toContain('the server ran out of memory');
    it.stage().answer('session.resume', () => {
      throw it.stage().refuse({ code: 'offline', message: 'No answer.', fix: 'Try later.' });
    });
    await it.press('Go on');
    expect(it.asked('session.resume')).toEqual([{ session: 'home/7' }]);
    expect(it.text()).toContain('No answer. Try later.');
  });

  test('a line to it starts it first', async () => {
    it.stage().answer('session.resume', () => it.stage().deck.session('home/7') as never);
    await it.type(FIELD, 'and the tags');
    await it.press('Send');
    expect(it.asked('session.resume')).toHaveLength(2);
    expect(it.asked('session.say')).toEqual([{ session: 'home/7', text: 'and the tags' }]);
  });
});

describeStage('task-gone', (it) => {
  test('a link to a closed task says so and leads on', async () => {
    await it.until(() => it.text('main').includes('This task is not there any more'));
    expect(it.button('All servers')?.getAttribute('href')).toBe('#/');
  });

  test('a link to a shell beside a task is the page of that task, with the shell in front', async () => {
    it.stage().nav.go({ at: 'session', session: 'home/6' });
    await it.until(() => it.text('main').includes('Agent'));
    expect(it.text('[role="tab"][aria-selected="true"]')).toBe('Shell');
    expect(it.text('main h1')).toBe('acme/shop');
  });
});

describeStage('task-long', (it) => {
  /** What the browser would measure: the micro-DOM lays nothing out. */
  const scroll = async (top: number, content = 9000): Promise<void> => {
    const box = it.page().find('main section[tabindex="0"]');
    expect(box).not.toBeNull();
    if (box === null) return;
    box.clientHeight = 800;
    box.scrollHeight = content;
    it.page().scroll(box, { top });
    await it.settle();
  };
  const rows = (): number => it.page().all('main ol > li[data-key]').length;

  test('draws only the end of it', async () => {
    await it.until(() => rows() > 0);
    expect(rows()).toBeLessThan(100);
    expect(it.button('To the end')).toBeUndefined();
  });

  test('who scrolls up gets what came before, and a way back', async () => {
    await scroll(8200);
    const drawn = rows();
    await scroll(4000);
    expect(it.button('To the end')).toBeDefined();
    await scroll(500);
    expect(rows()).toBeGreaterThan(drawn);
    it.stage().push('home/8', at([{ t: 'say', text: 'are you there?' }], later));
    await it.settle();
    expect(it.button('New')?.textContent).toBe('New');
    await it.press('New');
    expect(it.text('main')).toContain('are you there?');
  });

  test('older pages are read on the way up; one that fails is asked for again by hand', async () => {
    it.stage().answer('session.earlier', () => {
      throw it.stage().refuse({ code: 'offline', message: 'The page did not come.' });
    });
    const asked = (): number => it.asked('session.earlier').length;
    const before = asked();
    for (let turn = 0; turn < 40 && asked() === before; turn++) {
      await scroll(4000);
      await scroll(10);
    }
    expect(asked()).toBe(before + 1);
    expect(it.text('main')).toContain('The page did not come.');
    await scroll(4000);
    await scroll(10);
    expect(asked()).toBe(before + 1);
    it.stage().answer('session.earlier', () => ({
      from: 0,
      events: at([{ t: 'say', text: 'the very first line' }], later),
    }));
    await it.press('Read again');
    await scroll(4000);
    await scroll(10);
    expect(asked()).toBe(before + 2);
    expect(it.text('main')).toContain('the very first line');
    expect(it.text('main')).toContain('The task began here');
  });
});

describeStage(
  'task-works',
  (it) => {
    test('a server that is away says so on the page of its task, and gives no old numbers', async () => {
      await it.until(() => /cpu/.test(it.text('main aside')));
      it.stage().setBox('home/box-1', {
        state: 'offline',
        why: { code: 'offline', message: 'No route to box-1.', fix: 'Is it switched on?' },
      });
      await it.settle();
      expect(it.text('main section')).toContain('No route to box-1. Is it switched on?');
      expect(it.text('main aside')).toContain('box-1');
      expect(it.text('main aside')).not.toMatch(/cpu|mem|disk/);
      it.stage().setBox('home/box-1', { state: 'online', why: undefined });
      await it.settle();
      expect(it.text('main')).not.toContain('No route to box-1.');
      expect(it.text('main aside')).toMatch(/cpu/);
    });
  },
  { media: [ROOMY, BESIDE] },
);
