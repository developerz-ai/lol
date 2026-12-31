// Ways to lose a text: a roll back of what nobody has seen, a page that is left, a save that is
// dropped, a paste that is cut. In each of them it stays, or somebody is asked first.
import { expect, test } from '@ultimat3/testing';
import { MAX_FILE_BYTES } from '@web/protocol';
import { browserOfFile, NOW, openFile, WAS } from '../../../../test/open-file';
import { type Driver, describeStage } from '../../../../test/stage';

const keeping = (it: Driver): void => {
  const file = openFile(it);
  const { ask, code, edit, field, head, open, read, state, tell } = file;
  const shown = (): string => it.text('dialog [data-file]');
  const isAsked = (): boolean => it.button('Keep it') !== undefined;
  const save = () => it.key('dialog [data-file]', 's', { ctrlKey: true });
  /** What each roll back since then was asked for. */
  const seen = (since: number): readonly unknown[] =>
    it
      .asked('files.restore')
      .slice(since)
      .map((each) => (each as { seen: unknown }).seen);
  /** Closing the tab, or loading it anew: whether the browser asks first. */
  const isWarned = (): boolean => {
    const event = new Event('beforeunload', { cancelable: true });
    dispatchEvent(event);
    return event.defaultPrevented;
  };

  test('what is gone for git and there all the same is not written over without a question', async () => {
    const before = ask('files.restore');
    Object.assign(file, { change: state('gone'), isThere: true, now: 'hours of work\n' });
    await open();
    await it.press('Bring it back');
    await it.until(isAsked);
    expect([file.now, seen(before)]).toEqual(['hours of work\n', [null]]);
    expect(it.text('dialog[open] p')).toContain('nothing was rolled back');
    // What is there is what one sees by now.
    expect(shown()).toContain('hours of work');
    await it.press('Keep it');
    await it.until(() => !isAsked());
    expect(file.now).toBe('hours of work\n');
    expect(ask('files.restore')).toBe(before + 1);
    await it.press('Roll back all');
    await it.press('Roll back');
    await it.until(() => file.now === WAS);
    expect(seen(before)).toEqual([null, 'of hours of work\n']);
  });

  test('what an agent writes while somebody is asked is not rolled back with the rest', async () => {
    const before = ask('files.restore');
    file.change = state('changed');
    await open({ isChange: true });
    await it.press('Roll back all');
    await it.until(isAsked);
    await tell(state('changed', { at: 2 }), `${NOW}news();\n`);
    await it.press('Roll back');
    await it.until(() => it.text('dialog').includes('nothing was rolled back'));
    expect([file.now, seen(before)]).toEqual([`${NOW}news();\n`, [`of ${NOW}`]]);
    expect(shown()).toContain('news();');
    await it.press('Roll back');
    await it.until(() => file.now === WAS);
    await it.until(() => !isAsked());
    expect(seen(before)).toEqual([`of ${NOW}`, `of ${NOW}news();\n`]);
  });

  test('with a text of one’s own, what was seen of the server is what it was typed in', async () => {
    const before = ask('files.restore');
    file.change = state('changed');
    await edit();
    await it.type('dialog textarea', 'mine\n');
    await tell(state('changed', { at: 2 }), 'theirs\n');
    await it.until(() => shown().includes('changed on the server'));
    await it.press('Changes');
    await it.press('Roll back all');
    await it.press('Roll back');
    await it.until(() => it.text('dialog').includes('nothing was rolled back'));
    expect([file.now, seen(before)]).toEqual(['theirs\n', [`of ${NOW}`]]);
    await it.press('Keep it');
    await it.until(() => !isAsked());
    expect(head()).toContain('Not saved');
    await it.press('Text');
    await it.press('Open what is on the server');
    await it.until(() => !head().includes('Not saved'));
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
