// Ways to lose a text: a page that is left, a save that is dropped, a paste that is cut, an answer
// that comes late. In each of them it stays, or somebody is asked first.
import { expect, test } from '@ultimat3/testing';
import { MAX_FILE_BYTES } from '@web/protocol';
import { browserOfFile, NOW, openFile } from '../../../../test/open-file';
import { type Driver, describeStage } from '../../../../test/stage';

const keeping = (it: Driver): void => {
  const file = openFile(it);
  const { ask, code, edit, field, head, open, read, state, tell } = file;
  const shown = (): string => it.text('dialog [data-file]');
  const save = () => it.key('dialog [data-file]', 's', { ctrlKey: true });
  /** Closing the tab, or loading it anew: whether the browser asks first. */
  const isWarned = (): boolean => {
    const event = new Event('beforeunload', { cancelable: true });
    dispatchEvent(event);
    return event.defaultPrevented;
  };

  test('what was read first and comes last is not what the server has', async () => {
    file.change = state('changed');
    const { promise, resolve } = Promise.withResolvers<void>();
    [file.late, file.now] = [promise, 'old\n'];
    await open();
    file.late = undefined;
    await tell(state('changed', { at: 2 }), 'new\n');
    await it.until(() => code() === 'new\n');
    resolve();
    await it.settle();
    await it.settle();
    expect(code()).toBe('new\n');
    // And a save is one over that.
    await it.press('Edit');
    await it.type('dialog textarea', 'mine\n');
    await save();
    await it.until(() => file.now === 'mine\n');
  });

  test('asked for in place of one’s own text it takes that away, whichever read is the last', async () => {
    file.change = state('changed');
    await edit();
    await it.type('dialog textarea', 'mine\n');
    await tell(state('changed', { at: 2 }), 'theirs\n');
    await it.until(() => shown().includes('changed on the server'));
    const { promise, resolve } = Promise.withResolvers<void>();
    file.late = promise;
    await it.press('Open what is on the server');
    file.late = undefined;
    await tell(state('changed', { at: 3 }), 'theirs, later\n');
    await it.settle();
    resolve();
    await it.until(() => field()?.value === 'theirs, later\n');
    expect(head()).not.toContain('Not saved');
  });

  test('one’s own text goes for that of the server only once that is there to be read', async () => {
    file.change = state('changed');
    await edit();
    await it.type('dialog textarea', 'mine\n');
    await tell(state('changed', { at: 2 }), 'theirs\n');
    await it.until(() => shown().includes('changed on the server'));
    const { promise, resolve } = Promise.withResolvers<void>();
    file.late = promise;
    await it.press('Open what is on the server');
    file.late = undefined;
    // Deleted before the answer comes: that text is not shown any more.
    await tell(state('gone'));
    await it.until(() => shown().includes('It is not there any more.'));
    resolve();
    await it.settle();
    await it.settle();
    expect([field()?.value, head().includes('Not saved')]).toEqual(['mine\n', true]);
    expect(shown()).toContain('It is not there any more.');
    await it.press('Throw my text away');
    await it.until(() => !it.text('dialog').includes('Not saved'));
  });

  test('that a file is gone stays said when an older answer has its text', async () => {
    file.change = state('changed');
    await read();
    const { promise, resolve } = Promise.withResolvers<void>();
    file.late = promise;
    await tell(state('changed', { at: 2 }), 'older\n');
    file.late = undefined;
    file.isOldRelay = true;
    await tell(state('gone'));
    await it.until(() => shown().includes('It is not there any more.'));
    resolve();
    await it.settle();
    await it.settle();
    expect(shown()).toContain('It is not there any more.');
    expect(shown()).not.toContain('older');
  });

  test('a page with something not saved is not left without a question', async () => {
    await edit();
    expect(isWarned()).toBe(false);
    await it.type('dialog textarea', 'mine\n');
    expect(isWarned()).toBe(true);
    it.stage().nav.close();
    await it.settle();
    expect(isWarned()).toBe(true);
    await open();
    await it.press('Save');
    await it.until(() => file.now === 'mine\n');
    await it.settle();
    expect(isWarned()).toBe(false);
  });

  test('signed out, the page stays while something is not saved', async () => {
    await edit();
    await it.type('dialog textarea', 'mine\n');
    it.stage().signOut();
    await it.until(() => it.button('Sign in') !== undefined);
    expect(it.stage().left()).toBe(0);
    expect(it.text()).toContain('You are signed out.');
    // In a tab of its own, or the text would be gone.
    const link = it.button('Sign in') as { getAttribute(name: string): string | null } | undefined;
    expect(link?.getAttribute('href')).toEndWith('/sign-in');
    expect(link?.getAttribute('target')).toBe('_blank');
    it.page().fire(it.page().all('dialog').at(-1)?.querySelector('button') as never, 'click');
    await it.until(() => it.button('Sign in') === undefined);
    expect(field()?.value).toBe('mine\n');
    await it.press('Save');
    await it.until(() => file.now === 'mine\n');
    await it.settle();
    it.stage().signOut();
    expect(it.stage().left()).toBe(1);
  });

  test('what is too large to be saved is all there, and says so', async () => {
    await edit();
    expect(it.page().find('dialog textarea')?.hasAttribute('maxlength')).toBe(false);
    const writes = ask('files.write');
    // By its bytes: each of these letters has two.
    const large = 'ü'.repeat(MAX_FILE_BYTES / 2 + 1);
    await it.type('dialog textarea', large);
    await save();
    await it.until(() => shown().includes('at most 256 KB'));
    expect([ask('files.write'), file.now]).toEqual([writes, NOW]);
    expect([field()?.value.length, head().includes('Not saved')]).toEqual([large.length, true]);
    await it.type('dialog textarea', large.slice(1));
    await save();
    await it.until(() => file.now === large.slice(1));
    expect(shown()).not.toContain('at most 256 KB');
  });

  test('a save that is asked for during another one comes after it', async () => {
    await edit();
    const writes = ask('files.write');
    const { promise, resolve } = Promise.withResolvers<void>();
    file.slow = promise;
    await it.type('dialog textarea', 'one\n');
    await save();
    await it.type('dialog textarea', 'one\ntwo\n');
    await save();
    await save();
    expect(ask('files.write')).toBe(writes + 1);
    resolve();
    await it.until(() => file.now === 'one\ntwo\n');
    await it.until(() => !head().includes('Not saved'));
    expect(ask('files.write')).toBe(writes + 2);
  });

  test('and not at all where the first one was refused', async () => {
    await edit();
    const writes = ask('files.write');
    const { promise, resolve } = Promise.withResolvers<void>();
    file.slow = promise;
    await it.type('dialog textarea', 'one\n');
    await save();
    await save();
    file.now = 'theirs\n';
    resolve();
    await it.until(() => shown().includes('has changed meanwhile'));
    await it.settle();
    expect([ask('files.write'), file.now]).toEqual([writes + 1, 'theirs\n']);
    // Nor later by itself, with the next one.
    await it.press('Open what is on the server');
    await it.until(() => field()?.value === 'theirs\n');
    await it.type('dialog textarea', 'mine\n');
    await save();
    await it.until(() => file.now === 'mine\n');
    await it.settle();
    expect(ask('files.write')).toBe(writes + 2);
  });

  test('what an agent has written and committed at once is followed as well', async () => {
    await read();
    [file.now, file.was, file.commit] = [`// new\n${NOW}`, `// new\n${NOW}`, 'd'];
    await it.until(() => code() === file.now);
    // Typed on, it is compared with the commit of now.
    await it.press('Edit');
    await it.type('dialog textarea', `// new\n${NOW}more\n`);
    await it.until(() => head().includes('+1'));
    [file.now, file.was, file.commit] = ['theirs\n', 'theirs\n', 'e'];
    await it.until(() => shown().includes('changed on the server'));
    await it.press('Open what is on the server');
    await it.until(() => field()?.value === 'theirs\n');
  });
};

describeStage('shells', keeping, { globals: browserOfFile });
