// The first page and what is around it, as a browser runs them: the real components over a
// made-up deck.
import { expect, test } from '@ultimat3/testing';
import type { Alert, Problem } from '@web/protocol';
import { describeStage } from '../../../test/stage';
import { session } from '../stage/scene';

const OFFLINE: Problem = { code: 'offline', message: 'It is off.', fix: 'Turn it on.' };

describeStage('fleet', (it) => {
  const main = () => it.text('main');
  const href = (words: string) => it.button(words)?.getAttribute('href');

  test('what waits for a person is on top, in the words of the one who waits', async () => {
    await it.settle();
    const top = main().slice(0, main().indexOf('cpu'));
    expect(top).toContain('Waits for you');
    // The question itself, the reason, the goal of what is done.
    expect(top).toContain('And one more question.');
    expect(top).toContain('openrouter: 402, no credit left');
    expect(top).toContain('acme/api');
    expect(top).not.toContain('acme/mobile');
    expect(it.stage().deck.needs()).toHaveLength(3);
    expect(it.text('aside')).toContain('Servers3');
    expect(document.title).toBe('(3) Servers · lol');
  });

  test('a task at work says how far it is and how long it takes; without a guess, since when', async () => {
    expect(main()).toContain('57%21m left');
    const now = it.stage().deck.now();
    it.stage().set('home/1', { eta: null, startedAt: now - 9 * 60_000 });
    await it.settle();
    // The percent is the list's own then.
    expect(main()).toContain('4 of 7for 9m');
    expect(it.text('aside')).toContain('57%');
    it.stage().set('home/1', { todo: { done: 120, total: 160 } });
    await it.settle();
    expect(main()).toContain('57%for 9m');
    it.stage().set('home/1', { percent: null });
    await it.settle();
    expect(main()).toContain('works for 9m');
    expect(main()).not.toContain('57%');
    it.stage().set('home/1', { percent: 57 });
  });

  test('a list that grows is cut, and shown whole when asked', async () => {
    const now = it.stage().deck.now();
    for (const at of [1, 2, 3, 4]) {
      const more = { state: 'done', unseen: true, name: `acme/lib-${at}`, prs: [] } as const;
      it.stage().add(session('home', `more-${at}`, 'box-1', now, more));
    }
    await it.settle();
    const top = () => main().slice(0, main().indexOf('cpu'));
    expect(top()).toContain('and 2 more');
    expect(top()).not.toContain('acme/lib-4');
    await it.press('and 2 more');
    expect(top()).toContain('acme/lib-4');
    for (const at of [1, 2, 3, 4]) it.stage().drop(`home/more-${at}`);
    await it.settle();
  });

  test('a server that does not answer says why, and can be asked again', async () => {
    expect(main()).toContain('box-4 does not answer since 09:12.');
    it.stage().answer('box.reconnect', () => {
      throw it.stage().refuse(OFFLINE);
    });
    await it.press('Try again');
    expect(it.asked('box.reconnect')).toEqual([{ box: 'home/box-4' }]);
    expect(it.page().el.textContent).toContain('It is off. Turn it on.');
    await it.press('Close');
    expect(it.page().el.textContent).not.toContain('It is off.');
  });

  test('without a reason it says when it was last seen', async () => {
    const now = it.stage().deck.now();
    it.stage().setBox('home/box-3-with-a-name-that-is-much-too-long', {
      state: 'offline',
      why: undefined,
    });
    it.stage().tick(120_000);
    await it.settle();
    expect(it.stage().deck.now()).toBe(now + 120_000);
    expect(main()).toContain('The server does not answer.');
    expect(main()).toContain('last seen 2m ago');
    it.stage().setBox('home/box-3-with-a-name-that-is-much-too-long', { state: 'online' });
  });

  test('one that takes no key leads to where it gets one', async () => {
    it.stage().setBox('home/box-4', { state: 'refused', why: OFFLINE });
    await it.settle();
    expect(href('Give access')).toBe('#/box/home/box-4');
    expect(it.text('aside')).toMatch(/box-4 \S+ no access/);
    // New, and waiting for a yes to its key: a question, no trouble.
    it.stage().setBox('home/box-4', { state: 'refused', why: { ...OFFLINE, isFirst: true } });
    await it.settle();
    expect(it.text('aside')).toMatch(/box-4 \S+ is it yours\?/);
    it.stage().setBox('home/box-4', { state: 'connecting' });
    await it.settle();
    expect(main()).toContain('box-4connecting');
    it.stage().setBox('home/box-4', { state: 'offline' });
    await it.settle();
    expect(it.text('aside')).toMatch(/box-4 \S+ offline/);
  });

  test('a new server says which step it is at', async () => {
    const setup = it.stage().deck.box('home/box-1')?.setup ?? [];
    it.stage().setBox('home/box-4', {
      state: 'setup',
      setup: setup.map((step, at) => ({
        ...step,
        state: at < 3 ? 'done' : at === 3 ? 'doing' : 'todo',
      })),
    });
    await it.settle();
    expect(main()).toContain('Setting up: lol, 4 of 7');
    expect(it.text('aside')).toMatch(/box-4 \S+ is set up/);
  });

  test('space is freed from here, and it says how much that was', async () => {
    const reclaim = [
      { id: 'docker-build', bytes: 5 * 1024 ** 3 },
      { id: 'packages', bytes: 1024 ** 3 },
    ];
    const alerts: readonly Alert[] = [{ kind: 'disk', level: 'bad', value: 91 } as Alert];
    it.stage().setBox('home/box-2', { care: { alerts, reclaim } });
    it.stage().answer('box.reclaim', () => reclaim);
    it.stage().answer('box.clean', () => ({ freed: 6 * 1024 ** 3 }));
    await it.settle();
    expect(main()).toContain('Disk almost full: 29GB left');
    expect(it.text('aside')).toMatch(/box-2 \S+ disk full/);
    await it.press('Free 6GB');
    expect(it.asked('box.clean')).toEqual([
      { box: 'home/box-2', ids: ['docker-build', 'packages'] },
    ]);
    expect(it.page().el.textContent).toContain('6GB freed on box-2.');
    await it.press('Close');
    it.stage().answer('box.reclaim', () => []);
    await it.press('Free 6GB');
    expect(it.page().el.textContent).toContain('Nothing on box-2 can go by itself.');
    it.stage().answer('box.reclaim', () => {
      throw it.stage().refuse(OFFLINE);
    });
    await it.press('Free 6GB');
    expect(it.page().el.textContent).toContain('It is off.');
  });

  test('every other thing that hurts has its words', async () => {
    const alerts = [
      { kind: 'memory', level: 'bad', value: 95 },
      { kind: 'load', level: 'high', value: 2.4 },
      { kind: 'oom', level: 'bad', value: 'postgres', at: it.stage().deck.now() - 12 * 60_000 },
      { kind: 'disk', level: 'high', value: 82 },
    ] as unknown as readonly Alert[];
    it.stage().setBox('home/box-2', { care: { alerts } });
    await it.settle();
    expect(main()).toContain('Memory almost full: 4.2GB left');
    expect(main()).toContain('Overloaded: load 2.4 per core');
    expect(main()).toContain('postgres was ended 12m ago: the server was out of memory');
    expect(main()).toContain('Disk fills up: 29GB left');
    it.stage().setBox('home/box-2', { vitals: undefined });
    await it.settle();
    expect(main()).toContain('Memory almost full');
    expect(main()).toContain('Disk almost full');
    expect(main()).toContain('cpu–mem–disk–');
  });

  test('a program that was killed is told with its time, and is no full server', async () => {
    const at = it.stage().deck.now() - 40_000;
    const killed = (level: Alert['level']): readonly Alert[] => [
      { kind: 'oom', level, value: 'tsc', at },
    ];
    it.stage().setBox('home/box-2', { care: { alerts: killed('warn') } });
    await it.settle();
    expect(main()).toContain('tsc was ended 40s ago: it reached its own memory limit');
    it.stage().setBox('home/box-2', { care: { alerts: killed('bad') } });
    await it.settle();
    expect(it.text('aside')).not.toContain('memory full');
    // The server's user may not read the kernel's words: then nobody says why.
    it.stage().setBox('home/box-2', {
      care: { alerts: [{ kind: 'oom', level: 'warn', value: '', at }] },
    });
    await it.settle();
    expect(main()).toContain('A program was ended 40s ago: out of memory');
  });

  test('a full server says that the next task waits', async () => {
    it.stage().setBox('home/box-1', { limit: 1 });
    await it.settle();
    expect(main()).toContain('full, the next one waits');
    it.stage().setBox('home/box-1', { limit: 9 });
    it.stage().setBox('home/box-2', { limit: 9 });
    it.stage().setBox('home/box-3-with-a-name-that-is-much-too-long', { limit: 9 });
    await it.settle();
    expect(main()).not.toContain('full, the next one waits');
  });

  test('a relay that is lost says so over what was there last, and how old that is', async () => {
    it.stage().setRelay('home', {
      state: 'lost',
      why: { code: 'unreachable', message: 'relay.example.com does not answer.' },
      seenAt: it.stage().deck.now() - 5 * 60_000,
    });
    await it.settle();
    expect(main()).toContain(
      'relay.example.com does not answer. Trying again. This is how it was 5m ago.',
    );
    expect(main()).toContain('acme/shop');
    it.stage().setRelay('home', { seenAt: null });
    await it.settle();
    expect(main()).toContain('does not answer. Trying again.');
    await it.press('Try again');
    it.stage().setRelay('home', {
      state: 'refused',
      why: { code: 'not_member', message: 'You have not joined this relay.', fix: 'Join it.' },
    });
    await it.settle();
    expect(main()).toContain('You have not joined this relay. Join it.');
    expect(href('Open settings')).toBe('#/settings/relays');
    it.stage().setRelay('home', {
      why: { code: 'old_page', message: 'This page is older than the relay.' },
    });
    await it.settle();
    expect(it.button('Load again')).toBeDefined();
    it.stage().setRelay('home', {
      why: { code: 'relay_changed', message: 'Another relay answers.', fix: 'Is it yours?' },
    });
    await it.settle();
    expect(main()).toContain('Another relay answers. Is it yours?');
    expect(it.button('Load again')).toBeUndefined();
    // Where it is taken off the list.
    expect(href('Open settings')).toBe('#/settings/relays');
    await it.press('I installed it anew');
    expect(it.text()).toContain('Only do this if you installed it yourself.');
    await it.press('Trust it');
    expect(main()).not.toContain('Another relay answers.');
  });

  test('a device that is offline is said once, not for each relay', async () => {
    await it.stage().deck.join({ address: 'relay-2.example.com', password: 'word' });
    const why = { code: 'no_network', message: 'This device is offline.' };
    for (const id of ['home', 'new']) it.stage().setRelay(id, { state: 'lost', why });
    await it.settle();
    expect(main().split('This device is offline.')).toHaveLength(2);
    await it.press('Try again');
    expect(main()).not.toContain('This device is offline.');
    // Refused for something that may pass, like a token that ran out.
    it.stage().setRelay('new', { state: 'refused', why: { code: 'internal', message: 'Hm.' } });
    await it.settle();
    await it.press('Try again');
    expect(main()).not.toContain('Hm.');
    for (const id of ['home', 'new']) it.stage().setRelay(id, { state: 'online', why: undefined });
    await it.settle();
  });

  test('a new task starts on the server it was asked for on', async () => {
    await it.press('New task');
    // Its part of the deck is loaded first.
    await it.until(() => it.stage().nav.sheet() !== undefined);
    expect(it.stage().nav.sheet()).toMatchObject({ name: 'start' });
    it.stage().nav.close();
    await it.settle();
    await it.press('Add server');
    await it.until(() => it.stage().nav.sheet() !== undefined);
    expect(it.stage().nav.sheet()).toEqual({ name: 'add-box' });
    it.stage().nav.close();
    await it.settle();
  });
});
