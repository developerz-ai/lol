// A file as somebody works in it: its keys, what has changed in it, the search, and an agent that
// writes it at the same time.
import { expect, test } from '@ultimat3/testing';
import type { FakeField } from '../../../../test/fake-field';
import { FakeObserver } from '../../../../test/fake-observer';
import { browserOfFile, DIR, NOW, openFile } from '../../../../test/open-file';
import { type Driver, describeStage } from '../../../../test/stage';

const editor = (it: Driver): void => {
  const file = openFile(it);
  const { ask, caret, code, drawn, edit, field, head, hold, kinds, marks, open, panel, press } =
    file;
  const { read, state, tell, view, ways } = file;

  test('the keys of an editor, each of them one step to undo', async () => {
    file.now = 'if (a) {\n  b();\n}\n';
    await edit();
    caret(8);
    expect(await press('Enter')).toBe(true);
    expect(drawn()).toBe('if (a) {\n  |\n  b();\n}\n');
    expect(code()).toBe(field()?.value ?? '');
    await press('Tab');
    expect(drawn()).toBe('if (a) {\n    |\n  b();\n}\n');
    await press('Tab', { shiftKey: true });
    await press('/', { ctrlKey: true });
    expect(drawn()).toBe('if (a) {\n  // |\n  b();\n}\n');
    await press('ArrowDown', { altKey: true });
    expect(drawn()).toBe('if (a) {\n  b();\n  // |\n}\n');
    await press('ArrowUp', { altKey: true });
    expect(drawn()).toBe('if (a) {\n  // |\n  b();\n}\n');
    // Letters, and what an input method asks for, are the browser's.
    expect(await press('a')).toBe(false);
    expect(await press('Enter', { isComposing: true })).toBe(false);
    await it.press('Save');
    expect(file.now).toBe('if (a) {\n  // \n  b();\n}\n');
    expect(it.button('Save')).toBeUndefined();
  });

  test('without the command for it a key does the same', async () => {
    file.hasCommands = false;
    file.now = 'a\n';
    await edit();
    caret(1);
    await press('Tab');
    expect([drawn(), code()]).toEqual(['a |\n', 'a \n']);
    await it.type('dialog textarea', file.now);
  });

  test('Escape and then Tab leaves the text, and a second Escape is for the window', async () => {
    await edit();
    expect(await press('Escape')).toBe(true);
    expect(await press('Shift')).toBe(false);
    expect(await press('Tab', { shiftKey: true })).toBe(false);
    expect(await press('Tab')).toBe(false);
    expect(await press('Escape')).toBe(false);
    // Whoever goes on typing is back in it.
    await press('a');
    expect(await press('Escape')).toBe(true);
    expect(field()?.value).toBe(file.now);
  });

  test('a letter in the widest line and one line more cost no other line its style', async () => {
    // What is set around the lines each of them asks for anew: 0.35 s for a letter in 5,000 of them.
    const wide = 'w'.repeat(100);
    file.now = `${wide}\nend\n`;
    await edit();
    const around = (): string => {
      let all = '';
      for (let one = view() as unknown as Node | null; one !== null; one = one.parentNode) {
        all += (one as Partial<Element>).getAttribute?.('style') ?? '';
      }
      return all;
    };
    const before = around();
    expect(before).toContain('--widest');
    await it.type('dialog textarea', `${wide}w\nend\n`);
    expect(around()).toBe(before);
    await it.type('dialog textarea', `${wide}w\n\nend\n`);
    expect(around()).toBe(before);
    // The field is as high as its lines, and hands on nothing to the text in it.
    const own = it.page().find('dialog textarea')?.getAttribute('style');
    expect(own).toContain('4 * var(--line)');
    expect(own).not.toContain('--total');
    await it.press('Save');
  });

  test('a page up and down goes by what is in sight, and takes along what is marked', async () => {
    file.now = Array.from({ length: 100 }, (_, n) => `line ${n}`).join('\n');
    await edit();
    Object.assign(view() ?? {}, { clientHeight: 240 });
    caret(3);
    await press('PageDown');
    expect(drawn()).toContain('lin|e 10\n');
    expect(view()?.scrollTop).toBe(200);
    await press('PageDown', { shiftKey: true });
    expect(field()?.value.slice(field()?.selectionStart, field()?.selectionEnd)).toMatch(
      /^e 10\n[\s\S]*lin$/,
    );
    await press('PageUp', { shiftKey: true });
    await press('PageUp', { shiftKey: true });
    expect([field()?.selectionStart, field()?.selectionDirection]).toEqual([3, 'backward']);
  });

  test('what has changed is marked at its lines, and what stood there is one press away', async () => {
    file.change = state('changed', { added: 2, removed: 2 });
    await read();
    await it.until(() => marks().length === 3);
    expect(kinds()).toEqual(['changed', 'removed', 'added']);
    expect(marks().map((one) => one.getAttribute('aria-label') ?? one.textContent)).toEqual([
      'Changed at line 2',
      'Removed above line 4',
      'New at line 5',
    ]);
    expect(head()).toContain('+2−2');
    await it.press('Changed at line 2');
    expect(panel()?.querySelector('pre')?.textContent).toBe('old();');
    expect(document.activeElement).toBe(panel() as never);
    await it.press('Changed at line 2');
    expect(panel()).toBeNull();
    // An addition took the place of nothing: its colour says all there is, and it is nothing to press.
    expect(marks().map((one) => one.tagName)).toEqual(['button', 'button', 'span']);
    // By the arrows from one to the next that can be pressed, and not beyond the last.
    it.page().fire(marks()[0] as never, 'keydown', {
      key: 'ArrowDown',
      preventDefault: () => undefined,
      stopPropagation: () => undefined,
    });
    expect(document.activeElement).toBe(marks()[1] as never);
    it.page().fire(marks()[1] as never, 'keydown', {
      key: 'ArrowDown',
      preventDefault: () => undefined,
      stopPropagation: () => undefined,
    });
    expect(document.activeElement).toBe(marks()[1] as never);
    expect(marks().map((one) => one.getAttribute('tabindex'))).toEqual(['-1', '0', null]);
  });

  test('F7 goes from change to change, and Escape gives the keys back to the text', async () => {
    file.change = state('changed');
    await read();
    await it.until(() => marks().length === 3);
    const key = (name: string, more: Readonly<Record<string, unknown>> = {}) =>
      it.key('dialog [data-file]', name, more);
    expect(await key('F7')).toBe(true);
    expect(panel()?.getAttribute('aria-label')).toBe('Changed at line 2');
    await key('F7');
    expect(panel()?.getAttribute('aria-label')).toBe('Removed above line 4');
    // It goes to what is only new as well, and shows nothing of it: the keys are with the text then.
    await key('F7');
    expect([panel(), marks()[2]?.hasAttribute('data-here')]).toEqual([null, true]);
    expect(document.activeElement).toBe(view() as never);
    await key('F7', { shiftKey: true });
    expect(panel()?.getAttribute('aria-label')).toBe('Removed above line 4');
    await key('F7', { shiftKey: true });
    expect(panel()?.getAttribute('aria-label')).toBe('Changed at line 2');
    // There is none before it.
    await key('F7', { shiftKey: true });
    expect(panel()?.getAttribute('aria-label')).toBe('Changed at line 2');
    await it.key('dialog section section section', 'Escape');
    expect(panel()).toBeNull();
    // The strip at the edge: a press there goes to the nearest one.
    Object.assign(view() ?? {}, { clientHeight: 60, scrollTop: 2000 });
    await it.press('Go to a change');
    expect(view()?.scrollTop).toBe(0);
  });

  test('words are looked for in all of the text, there and back again', async () => {
    file.now = 'one two\nOne\nthree one\n';
    await read();
    const say = (): string => it.text('dialog search [role="status"]');
    expect(await hold('f', { ctrlKey: true })).toBe(true);
    await it.type('dialog search input', 'one');
    expect(say()).toBe('1 of 3');
    await it.key('dialog search input', 'Enter');
    await it.key('dialog search input', 'Enter');
    expect(say()).toBe('3 of 3');
    await it.key('dialog search input', 'Enter');
    expect(say()).toBe('1 of 3');
    await it.key('dialog search input', 'Enter', { shiftKey: true });
    expect(say()).toBe('3 of 3');
    await it.press('Match case');
    expect(say()).toBe('2 of 2');
    await it.type('dialog search input', 'nowhere');
    expect(say()).toBe('Not found');
    await it.type('dialog search input', 'three');
    await it.key('dialog search', 'Escape');
    expect(it.page().find('dialog search')).toBeNull();
    // By the key alone it goes on with the same words.
    await it.key('dialog [data-file]', 'F3');
    expect(say()).toBe('1 of 1');
    await it.key('dialog [data-file]', 'F3');
    await it.key('dialog search', 'Escape');
  });

  test('while one types the search begins with what is marked, and ends by marking what it found', async () => {
    file.now = 'one two\none\n';
    await edit();
    caret(0, 3);
    await hold('f', { ctrlKey: true });
    const input = it.page().find('dialog search input') as unknown as FakeField | null;
    expect(input?.value).toBe('one');
    await it.key('dialog search input', 'Enter');
    await it.key('dialog search', 'Escape');
    expect([field()?.selectionStart, field()?.selectionEnd]).toEqual([8, 11]);
    // Open, it is what Escape in the text closes first.
    await hold('f', { ctrlKey: true });
    expect(await press('Escape')).toBe(true);
    expect(it.page().find('dialog search')).toBeNull();
  });

  test('the changes are one of the ways to look at it, and nothing there writes the file', async () => {
    file.change = state('changed');
    await open({ isChange: true });
    await it.until(() => it.text('dialog [data-file]').includes('old();'));
    expect([field() === null, it.button('Edit') === undefined, ways()]).toEqual([
      ...[true, true],
      ['Text', 'Changes'],
    ]);
    const all = it.page().all('dialog [data-file] button');
    expect(all.map((one) => one.getAttribute('aria-label') ?? one.textContent)).toEqual([
      ...['Files', 'Text', 'Changes', 'Previous change (Shift F7)', 'Next change (F7)'],
      ...['Go to line 2', 'Go to line 4', 'Go to line 5'],
    ]);
  });

  test('a file that is gone is shown as it was', async () => {
    file.change = state('gone');
    await open();
    await it.until(() => it.text('dialog [data-file]').includes('old();'));
    expect(head()).toContain('Deleted');
    expect(it.text('dialog [data-file]')).not.toContain('It is not there any more.');
    expect([it.button('Edit') === undefined, ways()]).toEqual([true, []]);
  });

  test('all of a new file is new: it is counted, and not marked line by line', async () => {
    file.change = state('new');
    file.was = null;
    await read();
    await it.until(() => head().includes('+5'));
    expect(marks()).toEqual([]);
    it.page().fire(it.page().all('dialog [data-file] fieldset button')[1] as never, 'click');
    await it.until(
      () => it.page().find('dialog [data-file] fieldset')?.textContent === 'TextChanges',
    );
    await it.until(() => it.button('Edit') === undefined);
  });

  test('of one with another name now it is the old one that is compared', async () => {
    file.change = state('changed', { was: 'lib/b.ts' });
    await read();
    await it.until(() => marks().length === 3);
    expect(it.asked('files.before').at(-1)).toMatchObject({ path: `${DIR}/lib/b.ts` });
  });

  test('with an older relay it is a text as before, and nothing is said of it', async () => {
    file.isOldRelay = true;
    file.change = state('changed');
    await read();
    await it.settle();
    expect([marks().length, ways()]).toEqual([0, []]);
    expect(it.text('dialog [data-file]')).not.toContain('What is that?');
    it.stage().nav.close();
    await it.settle();
    // One that is gone says so.
    file.change = state('gone');
    await open({ isChange: true });
    await it.until(() => it.text('dialog [data-file]').includes('It is not there any more.'));
  });

  test('the text of a part nobody has seen is there, without its colours', async () => {
    FakeObserver.isOff = true;
    file.now = 'const a = 1;\n'.repeat(400);
    await read();
    await it.press('Edit');
    await it.type('dialog textarea', `${file.now}${'let b;\n'.repeat(400)}`);
    expect(code()).toBe(`${file.now}${'let b;\n'.repeat(400)}`);
    expect(it.page().all('dialog pre [data-n] > span > span')).toEqual([]);
    await it.type('dialog textarea', file.now);
  });

  test('what an agent writes is there at once, and what somebody looks at stays in sight', async () => {
    file.change = state('changed');
    await read();
    await it.until(() => marks().length === 3);
    await it.press('Changed at line 2');
    Object.assign(view() ?? {}, { scrollTop: 40 });
    await tell(state('changed', { at: 2 }), `// new\n${NOW}`);
    await it.until(() => code() === file.now);
    expect(view()?.scrollTop).toBe(60);
    // The panel is still that of the same change, which is a line further down now.
    expect(panel()?.getAttribute('aria-label')).toBe('Changed at line 3');
    // A commit: git has nothing to say of it any more.
    file.was = file.now;
    await tell(undefined);
    await it.until(() => marks().length === 0);
    expect([panel(), head().includes('+')]).toEqual([null, false]);
    // One that is taken away is shown as it was.
    await tell(state('gone', { at: 3 }));
    await it.until(() => head().includes('Deleted'));
  });

  test('in an open field an agent writes around the caret', async () => {
    await edit();
    caret(NOW.indexOf('const b'));
    await tell(state('changed', { at: 2 }), `// new\n${NOW}`);
    await it.until(() => field()?.value === file.now);
    expect(drawn()).toContain('mine();\n|const b');
  });

  test('what was typed stays when the file is another by then, and one can choose', async () => {
    await edit();
    await it.type('dialog textarea', 'mine\n');
    await tell(state('changed', { at: 2 }), 'theirs\n');
    const says = (): boolean =>
      it.text('dialog [data-file]').includes('changed on the server since');
    await it.until(says);
    expect(field()?.value).toBe('mine\n');
    await it.press('Show the difference');
    await it.until(() => field() === null);
    expect(it.text('dialog [data-file]')).toMatch(/theirs.*mine/);
    await it.press('Back to the text');
    expect(field()?.value).toBe('mine\n');
    // A save is refused, and says the same.
    await it.press('Save');
    await it.until(() => it.text('dialog [data-file]').includes('has changed meanwhile'));
    expect(says()).toBe(false);
    await it.press('Show the difference');
    await it.until(() => field() === null);
    await it.press('Keep my text');
    await it.until(() => field() !== null);
    expect(says()).toBe(false);
    await it.press('Save');
    await it.until(() => file.now === 'mine\n');
    // The other way round.
    await it.type('dialog textarea', 'mine again\n');
    await tell(state('changed', { at: 3 }), 'theirs again\n');
    await it.until(says);
    await it.press('Open what is on the server');
    await it.until(() => field()?.value === 'theirs again\n');
  });

  test('a file with nothing in it is opened to be written, and not one that is emptied', async () => {
    file.now = '';
    await open();
    await it.until(() => field() !== null);
    expect(document.activeElement).toBe(field() as never);
    await it.press('Read');
    expect(field()).toBeNull();
    it.stage().nav.close();
    await it.settle();
    // Whoever types somewhere else by then goes on there.
    const { promise, resolve } = Promise.withResolvers<void>();
    file.late = promise;
    await open();
    const other = it.page().find('dialog input');
    (other as { focus?(): void } | null)?.focus?.();
    resolve();
    await it.until(() => field() !== null);
    expect(document.activeElement).toBe(other as never);
    it.stage().nav.close();
    await it.settle();
    file.now = NOW;
    file.change = state('changed');
    await read();
    await tell(state('changed', { at: 2 }), '');
    await it.until(() => code() === '');
    expect(field()).toBeNull();
  });

  test('read again after it was edited, the search gives its keys to the text that is there', async () => {
    file.now = 'one two\none\n';
    await edit();
    const gone = field();
    await it.press('Read');
    expect(field()).toBeNull();
    await hold('f', { ctrlKey: true });
    await it.type('dialog search input', 'two');
    await it.key('dialog search', 'Escape');
    expect(document.activeElement === (view() as never)).toBe(true);
    expect(document.activeElement === (gone as never)).toBe(false);
    // And it begins where somebody is there, not where they were in the field.
    await hold('f', { ctrlKey: true });
    await it.type('dialog search input', 'one');
    expect(it.text('dialog search [role="status"]')).toBe('1 of 2');
    await it.key('dialog search', 'Escape');
  });

  test('E begins to edit, and the head says which file it is', async () => {
    await read();
    expect(head()).toContain('src\u00a0/\u00a0a.ts');
    expect(await it.key('dialog [data-file]', 'e')).toBe(true);
    expect(field() === null).toBe(false);
    expect(await it.key('dialog [data-file]', 'e', { ctrlKey: true })).toBe(false);
    const writes = ask('files.write');
    // The browser would save the page with it.
    expect(await it.key('dialog [data-file]', 's', { ctrlKey: true })).toBe(true);
    expect(ask('files.write')).toBe(writes);
  });
};

describeStage('shells', editor, { globals: browserOfFile });
