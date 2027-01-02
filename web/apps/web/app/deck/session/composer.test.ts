// The line to lol as a browser runs it: what is sent, what is kept, what is offered.
import { expect, test } from '@ultimat3/testing';
import { type Driver, describeStage } from '../../../test/stage';
import { at } from './sample';

const FIELD = 'main textarea';
const LIST = 'div[role="listbox"]';
const later = 1_766_660_000_000;
const fieldSays = (it: Driver): string =>
  (it.page().find(FIELD) as unknown as HTMLTextAreaElement | null)?.value ?? 'no field';

describeStage(
  'task-works',
  (it) => {
    test('a line that was on its way when the page went stands in the field, and nothing sends it', async () => {
      await it.until(() => it.page().find(FIELD) !== null);
      expect(fieldSays(it)).toBe('also the docs\nand the tests');
      await it.settle();
      expect(it.asked('session.say')).toEqual([]);
      await it.type(FIELD, '');
      expect(it.kept.has('lol.draft.home/1')).toBe(false);
    });
  },
  { kept: { 'lol.draft.home/1': '{"text":"and the tests","sent":["also the docs",7]}' } },
);

describeStage(
  'task-works',
  (it) => {
    test('a command that was on its way is not put before the words typed since: it would take them as its own', async () => {
      await it.until(() => it.page().find(FIELD) !== null);
      await it.settle();
      expect(fieldSays(it)).toBe('check the tests');
      expect(it.text()).toContain('lol may not have got this: /effort high');
      expect(it.asked('session.say')).toEqual([]);
      // Loaded anew once more, it still stands there.
      await it.type(FIELD, 'check the tests too');
      expect(it.kept.get('lol.draft.home/1')).toBe(
        '{"text":"check the tests too","sent":["/model a","/effort high"]}',
      );
      await it.press('Remove /model a');
      expect(it.kept.get('lol.draft.home/1')).not.toContain('/model a');
      await it.key(FIELD, 'Enter');
      await it.press('Send again');
      expect(it.asked('session.say')).toEqual([
        { session: 'home/1', text: 'check the tests too' },
        { session: 'home/1', text: '/effort high' },
      ]);
      expect(it.text()).not.toContain('lol may not have got this');
      await it.settle();
      expect(it.kept.has('lol.draft.home/1')).toBe(false);
    });
  },
  { kept: { 'lol.draft.home/1': '{"text":"check the tests","sent":["/model a","/effort high"]}' } },
);

describeStage('task-works', (it) => {
  test('a line to a lol that works goes as it is, and stands there until lol wrote it down', async () => {
    await it.until(() => it.page().find(FIELD) !== null);
    let arrive = (): void => undefined;
    it.stage().answer(
      'session.say',
      () =>
        new Promise((done) => {
          arrive = () => done(null);
        }),
    );
    await it.type(FIELD, 'also the docs');
    expect(it.kept.get('lol.draft.home/1')).toContain('also the docs');
    expect(await it.key(FIELD, 'Enter', { shiftKey: true })).toBe(false);
    expect(await it.key(FIELD, 'Enter')).toBe(true);
    expect(it.asked('session.say')).toEqual([{ session: 'home/1', text: 'also the docs' }]);
    expect(it.text('main')).toContain('also the docson its way to lol');
    // Loaded anew now, the page has only this to know it from.
    expect(fieldSays(it)).toBe('');
    expect(it.kept.get('lol.draft.home/1')).toContain('also the docs');
    await it.type(FIELD, 'and the tests');
    expect(it.kept.get('lol.draft.home/1')).toMatch(/and the tests.*also the docs/);
    arrive();
    await it.settle();
    expect(it.kept.get('lol.draft.home/1')).toBe('{"text":"and the tests"}');
    await it.type(FIELD, '');
    it.stage().push('home/1', at([{ t: 'say', text: 'also the docs' }], later));
    await it.settle();
    expect(it.text('main')).not.toContain('on its way to lol');
    expect(it.kept.has('lol.draft.home/1')).toBe(false);
  });

  test('a line that did not arrive is back in the field, before what was typed since', async () => {
    it.stage().answer('session.say', () => {
      throw it.stage().refuse({ code: 'offline', message: 'box-1 does not answer.' });
    });
    await it.type(FIELD, 'lost?');
    await it.press('Send');
    expect(it.text()).toContain('box-1 does not answer.');
    expect(it.kept.get('lol.draft.home/1')).toContain('lost?');
    it.stage().answer('session.say', () => null);
    await it.type(FIELD, '');
  });

  test('a line that is refused after one went away and came back is in the field one sees', async () => {
    let refuse = (): void => undefined;
    it.stage().answer(
      'session.say',
      () =>
        new Promise((_, fail) => {
          refuse = () => fail(it.stage().refuse({ code: 'offline', message: 'Not now.' }));
        }),
    );
    await it.type(FIELD, 'lost again?');
    await it.press('Send');
    it.stage().nav.go({ at: 'fleet' });
    await it.until(() => it.page().find(FIELD) === null);
    it.stage().nav.go({ at: 'session', session: 'home/1' });
    await it.until(() => it.page().find(FIELD) !== null);
    // It is on its way, and may arrive yet.
    expect(fieldSays(it)).toBe('');
    await it.type(FIELD, 'and this');
    refuse();
    await it.until(() => fieldSays(it) === 'lost again?\nand this');
    expect(it.kept.get('lol.draft.home/1')).toBe('{"text":"lost again?\\nand this"}');
    it.stage().answer('session.say', () => null);
    await it.type(FIELD, '');
  });

  test('a command and words stay two lines when one of them is refused, and nothing typed is lost', async () => {
    let refuse = (): void => undefined;
    const waits = () =>
      new Promise<null>((_, fail) => {
        refuse = () => fail(it.stage().refuse({ code: 'offline', message: 'Not now.' }));
      });
    for (const [sent, since] of [
      ['/goal the whole cart', 'check the tests'],
      ['check the docs', '/effort high'],
    ] as const) {
      it.stage().answer('session.say', waits);
      await it.type(FIELD, sent);
      await it.press('Send');
      await it.type(FIELD, since);
      refuse();
      await it.until(() => it.text().includes('lol may not have got this'));
      expect(fieldSays(it)).toBe(since);
      expect(it.kept.get('lol.draft.home/1')).toBe(JSON.stringify({ text: since, sent: [sent] }));
      it.stage().answer('session.say', () => null);
      await it.press('Send again');
      expect(it.asked('session.say').at(-1)).toEqual({ session: 'home/1', text: sent });
      // What is typed meanwhile is the reader's.
      expect(fieldSays(it)).toBe(since);
      expect(it.kept.get('lol.draft.home/1')).toBe(JSON.stringify({ text: since }));
    }
    await it.type(FIELD, '');
  });

  test('lines that are refused are back in the order they were sent, whichever is refused first', async () => {
    for (const turns of [[[0], [1]], [[1], [0]], [[0, 1]], [[1, 0]]]) {
      const refuse: (() => void)[] = [];
      it.stage().answer(
        'session.say',
        () =>
          new Promise((_, fail) => {
            refuse.push(() => fail(it.stage().refuse({ code: 'offline', message: 'Not now.' })));
          }),
      );
      for (const line of ['one', 'two']) {
        await it.type(FIELD, line);
        await it.press('Send');
      }
      await it.type(FIELD, 'typed since');
      for (const turn of turns) {
        // Until then a page that is loaded anew has both to know of.
        expect(it.kept.get('lol.draft.home/1')).toBe('{"text":"typed since","sent":["one","two"]}');
        for (const each of turn) refuse[each]?.();
        await it.settle();
      }
      expect({ turns, field: fieldSays(it) }).toEqual({ turns, field: 'one\ntwo\ntyped since' });
      expect(it.kept.get('lol.draft.home/1')).toBe('{"text":"one\\ntwo\\ntyped since"}');
      it.stage().answer('session.say', () => null);
      await it.type(FIELD, '');
    }
  });

  test('lol’s commands are found as one types', async () => {
    await it.type(FIELD, '/c');
    expect(it.text('div[role="listbox"]')).toContain('/compact');
    await it.key(FIELD, 'ArrowDown');
    await it.key(FIELD, 'ArrowDown');
    await it.key(FIELD, 'ArrowUp');
    await it.key(FIELD, 'Tab');
    expect(it.kept.get('lol.draft.home/1')).toContain('/clear');
    await it.type(FIELD, '/pla');
    await it.key(FIELD, 'Enter');
    expect(it.kept.get('lol.draft.home/1')).toContain('/planx ');
    await it.type(FIELD, '');
  });

  test('a file goes along as its path; one that fails says why; one can be given up', async () => {
    const files = [new File(['x'], 'shot.png'), new File(['y'], 'big.log')];
    const { deck } = it.stage();
    const upload = deck.upload;
    (deck as { upload: typeof upload }).upload = (id, file, options) =>
      file.name === 'big.log'
        ? Promise.reject(
            it.stage().refuse({ code: 'too_large', message: 'It is larger than 25MB.' }),
          )
        : upload(id, file, options);
    const field = it.page().find(FIELD);
    let stopped = 0;
    const preventDefault = () => stopped++;
    it.page().fire(field, 'paste', { clipboardData: { files: [] }, preventDefault });
    expect(stopped).toBe(0);
    it.page().fire(field, 'paste', { clipboardData: { files }, preventDefault });
    await it.settle();
    expect(stopped).toBe(1);
    expect(it.kept.get('lol.draft.home/1')).toContain('@.lol-uploads/shot.png ');
    expect(it.text('main')).toContain('big.log: It is larger than 25MB.');
    await it.press('Remove big.log');
    expect(it.text('main')).not.toContain('big.log');
    await it.type(FIELD, '');
  });

  test('/model offers the models of the relay, and one that is taken is sent whole', async () => {
    await it.until(() => it.page().find(FIELD) !== null);
    await it.type(FIELD, '/model');
    // On its terminal lol would open a list nobody here sees.
    await it.key(FIELD, 'Escape');
    await it.press('Send');
    expect(it.kept.get('lol.draft.home/1')).toContain('/model ');
    expect(it.asked('session.say').some((each) => JSON.stringify(each).includes('/model'))).toBe(
      false,
    );
    expect(it.asked('provider.models')).toHaveLength(1);
    expect(it.text(LIST)).toContain('Claude Opus 5.5openrouter/anthropic/claude-opus-5.5');
    await it.type(FIELD, '/model opus');
    await it.key(FIELD, 'Enter');
    expect(it.asked('session.say').at(-1)).toEqual({
      session: 'home/1',
      text: '/model openrouter/anthropic/claude-opus-5.5',
    });
    expect(it.kept.get('lol.draft.home/1')).toBeUndefined();
    expect(it.asked('provider.models')).toHaveLength(1);
  });

  test('/effort offers its levels, and a tap sends one', async () => {
    await it.type(FIELD, '/effort ');
    expect(it.text(LIST)).toContain('autolol picks');
    await it.press('high');
    expect(it.asked('session.say').at(-1)).toEqual({ session: 'home/1', text: '/effort high' });
  });

  test('a list only the terminal has is a tap away', async () => {
    const before = it.asked('session.say').length;
    await it.type(FIELD, '/resume');
    await it.press('Send');
    expect(it.asked('session.say')).toHaveLength(before);
    expect(it.text()).toContain('/resume opens a list that only the terminal shows.');
    await it.press('Open the terminal');
    await it.arrives({ at: 'session', session: 'home/1', tab: 'term' });
    it.stage().nav.go({ at: 'session', session: 'home/1' });
    await it.settle();
  });

  test('/exit ends the task, and asks first while lol works', async () => {
    const before = it.asked('session.say').length;
    await it.type(FIELD, '/exit');
    await it.press('Send');
    expect(it.asked('session.say')).toHaveLength(before);
    expect(it.text('dialog')).toContain('lol is still working.');
    await it.press('Keep it');
    expect(it.asked('session.close')).toEqual([]);
  });

  test('a file goes on when its task is left, and ends in what is written there', async () => {
    const { deck, nav } = it.stage();
    const { upload } = deck;
    let end: { done: (path: string) => void; fail: (error: Error) => void } | undefined;
    (deck as { upload: typeof upload }).upload = (_, file, options) => {
      options?.onProgress?.(file.size / 2);
      return new Promise((done, fail) => {
        end = { done, fail };
      });
    };
    const attach = async (name: string): Promise<void> => {
      const clipboardData = { files: [new File(['xy'], name)] };
      const preventDefault = (): void => undefined;
      it.page().fire(it.page().find(FIELD), 'paste', { clipboardData, preventDefault });
      await it.settle();
    };
    const leaves = async (): Promise<void> => {
      nav.go({ at: 'fleet' });
      await it.until(() => it.page().find(FIELD) === null);
    };
    const comes = async (): Promise<void> => {
      nav.go({ at: 'session', session: 'home/1' });
      await it.until(() => it.page().find(FIELD) !== null);
    };
    await it.type(FIELD, 'look at');
    await attach('a.bin');
    await leaves();
    end?.done('up/a.bin');
    await it.settle();
    expect(it.kept.get('lol.draft.home/1')).toBe('{"text":"look at @up/a.bin "}');
    await comes();
    expect(fieldSays(it)).toBe('look at @up/a.bin ');

    await attach('b.bin');
    await leaves();
    await comes();
    expect(it.text('main')).toContain('b.bin, 50%');
    end?.done('up/b.bin');
    await it.until(() => fieldSays(it) === 'look at @up/a.bin @up/b.bin ');
    expect(it.text('main')).not.toContain('b.bin, 50%');

    // One that fails says so wherever one is, and there as well.
    await attach('c.bin');
    await leaves();
    end?.fail(it.stage().refuse({ code: 'too_large', message: 'The disk is full.' }));
    await it.until(() => it.text().includes('c.bin: The disk is full.'));
    await comes();
    expect(it.text('main')).toContain('c.bin: The disk is full.');
    await it.press('Remove c.bin');
    // Who closed the task has no use for it.
    await attach('d.bin');
    await leaves();
    it.stage().drop('home/1');
    end?.fail(it.stage().refuse({ code: 'not_found', message: 'This session is gone.' }));
    await it.settle();
    expect(it.text()).not.toContain('This session is gone.');
    (deck as { upload: typeof upload }).upload = upload;
  });
});

describeStage('task-done', (it) => {
  const kept = (): string | undefined => it.kept.get('lol.draft.home/3');
  /** Sent, refused once the other is typed, and then over the field. */
  const refused = async (line: string, since: string): Promise<void> => {
    let refuse = (): void => undefined;
    it.stage().answer(
      'session.say',
      () =>
        new Promise((_, fail) => {
          refuse = () => fail(it.stage().refuse({ code: 'offline', message: 'Not now.' }));
        }),
    );
    await it.type(FIELD, line);
    await it.press('Send');
    await it.type(FIELD, since);
    refuse();
    await it.settle();
    it.stage().answer('session.say', () => null);
  };
  const last = (): unknown => it.asked('session.say').at(-1);

  test('what is sent again is the line as it went out, whatever lol does by then', async () => {
    await it.until(() => it.page().find(FIELD) !== null);
    it.stage().set('home/3', { state: 'working' });
    await it.settle();
    await refused('also the docs', '/effort high');
    it.stage().set('home/3', { state: 'done' });
    await it.settle();
    await it.press('Send again');
    expect(last()).toEqual({ session: 'home/3', text: 'also the docs' });

    await refused('fix the cart', 'and the docs');
    it.stage().set('home/3', { state: 'working' });
    await it.settle();
    await it.press('Send again');
    expect(last()).toEqual({ session: 'home/3', text: '/goal fix the cart' });
    it.stage().set('home/3', { state: 'done' });
    await it.type(FIELD, '');
  });

  test('a goal is back in the field as the goal it was, a message as what was chosen for it', async () => {
    await refused('fix the cart', '');
    expect(fieldSays(it)).toBe('/goal fix the cart');
    await it.press('Send');
    expect(last()).toEqual({ session: 'home/3', text: '/goal fix the cart' });
    await it.press('Message');
    await refused('why?', '');
    expect(fieldSays(it)).toBe('why?');
    expect(kept()).toBe('{"text":"why?","as":"message"}');
    await it.press('Send');
    expect(last()).toEqual({ session: 'home/3', text: 'why?' });
    expect(kept()).toBeUndefined();
  });

  test('a line that arrives leaves what is written since with what was chosen for it', async () => {
    await refused('/effort high', 'why?');
    await it.press('Message');
    await it.press('Send again');
    expect(last()).toEqual({ session: 'home/3', text: '/effort high' });
    await it.press('Send');
    expect(last()).toEqual({ session: 'home/3', text: 'why?' });
  });

  test('an answer that comes when nobody is there changes nothing that was done since', async () => {
    let answer = (arrives: boolean): void => void arrives;
    /** Sent, and something else is written before one goes and comes back. */
    const sends = async (line: string, since: string): Promise<void> => {
      const no = it.stage().refuse({ code: 'offline', message: 'Not now.' });
      it.stage().answer(
        'session.say',
        () =>
          new Promise((done, fail) => {
            answer = (arrives) => (arrives ? done(null) : fail(no));
          }),
      );
      await it.type(FIELD, line);
      await it.press('Send');
      await it.type(FIELD, since);
      await leaves();
      await comes();
    };
    const leaves = async (): Promise<void> => {
      it.stage().nav.go({ at: 'fleet' });
      await it.until(() => it.page().find(FIELD) === null);
    };
    const comes = async (): Promise<void> => {
      it.stage().nav.go({ at: 'session', session: 'home/3' });
      await it.until(() => it.page().find(FIELD) !== null);
    };
    // The one who hears of it is another than the one who wrote since.
    for (const [arrives, left] of [
      [true, { text: 'why?', as: 'message' }],
      [false, { text: 'why?', as: 'message', sent: ['/goal fix it'] }],
    ] as const) {
      await it.press('Goal');
      await sends('fix it', 'why?');
      await it.press('Message');
      await leaves();
      answer(arrives);
      await it.settle();
      expect(kept()).toBe(JSON.stringify(left));
      await comes();
    }
    // The line over the field, which is taken away while the next is on its way.
    await sends('and the docs', 'later');
    await it.press('Remove /goal fix it');
    await leaves();
    answer(true);
    await it.settle();
    expect(kept()).toBe(JSON.stringify({ text: 'later', as: 'message' }));
  });
});

describeStage('task-ended', (it) => {
  test('models that cannot be read are told once', async () => {
    await it.until(() => it.page().find(FIELD) !== null);
    it.stage().answer('provider.models', () => {
      throw it.stage().refuse({ code: 'offline', message: 'No list today.' });
    });
    await it.type(FIELD, '/model a');
    await it.type(FIELD, '/model ab');
    expect(it.text()).toContain('No list today.');
    expect(it.asked('provider.models')).toHaveLength(1);
  });
});
