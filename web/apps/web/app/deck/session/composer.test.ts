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

  test('two that are refused in one turn are both in the field', async () => {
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
    for (const each of refuse) each();
    await it.until(() => fieldSays(it) !== '');
    expect(fieldSays(it).split('\n').toSorted()).toEqual(['one', 'two']);
    it.stage().answer('session.say', () => null);
    await it.type(FIELD, '');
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
