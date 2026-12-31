// The right sidebar as somebody has it beside a task and beside terminals: what changed where they
// are, what the task has below it, and the ways to hide it, fold it and have it over the page.
import { spyOn } from 'bun:test';
import { expect, test } from '@ultimat3/testing';
import { browser } from '../../../test/browser';
import { type Driver, describeStage } from '../../../test/stage';
import { BESIDE, ROOMY } from '../parts/media';
import { agent, at, call, result } from '../session/sample';

const TASK = 'home/1';
const SHELL = 'home/6';
const SHOP = '/home/me/workspace/acme/shop';
const HERE = 'main aside';
const WIDE = [ROOMY, BESIDE];
const later = 1_766_660_000_000;

/** What git says from now on, wherever it is asked. */
const says = (it: Driver, files: readonly object[], rest: object = {}): void =>
  it.stage().answer(
    'files.changed',
    ({ dir }) =>
      ({
        files: files.map((file) => ({
          path: `${dir}/${(file as { name: string }).name}`,
          ...file,
        })),
        more: false,
        ...rest,
      }) as never,
  );

const task = browser();
describeStage(
  'task-works',
  (it) => {
    const here = (): string => it.text(HERE);
    const rows = () => [...it.page().all(`${HERE} ul button[data-row]`)];

    test('the repository stands on top, and below it what the task has', async () => {
      await it.until(() => here().includes('Changes'));
      expect(it.asked('files.changed')).toEqual([{ box: 'home/box-1', dir: SHOP }]);
      // The branch, what was not pushed and pulled, and its pull request with its checks.
      expect(here()).toContain('fix/voucher↑2 ↓1#15 invoices keep the price of their day open');
      expect(it.page().find(`${HERE} [aria-label="Checks are running"]`)).not.toBeNull();
      expect(here()).toContain('Changes8+141 −98');
      const parts = ['Changes', 'Goal', 'To do4 of 7', 'Pull requests', 'Agents', 'This run'];
      const order = parts.map((words) => here().indexOf(words));
      expect(order).toEqual(order.toSorted((a, b) => a - b));
      expect(order[0]).toBeGreaterThan(0);
      // All of it is in sight: no line over the transcript says it again.
      const line = 'Changes, list, pull requests and server';
      const titles = [...it.page().all('main button')].map((each) => each.getAttribute('title'));
      expect(titles).not.toContain(line);
    });

    test('a file says what happened to it, also to who sees no colours', () => {
      const words = rows().map((row) => row.textContent);
      expect(words[0]).toContain('total.ts src/cart changed +12 −3');
      expect(words.join('\n')).toMatch(/legacy-total\.ts src\/orders deleted +−64/);
      expect(words.at(-1)).toContain('voucher.test.ts tests new +48');
      const titles = rows().map((row) => row.getAttribute('title'));
      expect(titles).toContain('src/ui/basket-line.tsx\nrenamed from src/ui/line.tsx');
    });

    test('a press on one opens its changes in the files window', async () => {
      const row = rows().find((each) => each.textContent.includes('job.ts'));
      if (row === undefined) expect.unreachable('job.ts has changed');
      it.stage().answer('files.list', ({ dir }) => ({ dir, entries: [], more: false }));
      it.page().fire(row, 'click');
      // The window is a file of its own: until that is here, only the history tells of it.
      expect(it.stage().history.state).toMatchObject({
        deck: {
          sheet: {
            name: 'files',
            box: 'home/box-1',
            of: TASK,
            dir: SHOP,
            side: 'changes',
            at: { path: `${SHOP}/src/orders/job.ts`, kind: 'file', root: SHOP, isChange: true },
          },
        },
      });
      await it.until(() => it.page().find('dialog') !== null);
      it.stage().nav.close();
      await it.settle();
    });

    test('up and down walk the files', async () => {
      const [first, second] = rows();
      if (first === undefined || second === undefined) expect.unreachable('two rows');
      it.page().fire(first, 'keydown', { key: 'ArrowDown', preventDefault: () => undefined });
      expect(document.activeElement as unknown).toBe(second);
    });

    test('the branch is copied by a press; where the browser refuses it, that is said', async () => {
      const copied: string[] = [];
      const clipboard = task.globals.navigator.clipboard as { writeText?: unknown };
      clipboard.writeText = async (text: string) => void copied.push(text);
      await it.press('fix/voucher');
      expect(copied).toEqual(['fix/voucher']);
      expect(it.button('fix/voucher')?.getAttribute('title')).toBe('fix/voucher\nCopied');
      clipboard.writeText = async () => {
        throw new TypeError('Not here.');
      };
      await it.press('fix/voucher');
      expect(it.text()).toContain('Not here.');
    });

    test('its pull request leads there, and asks first as every link', async () => {
      const href = 'https://github.com/acme/shop/pull/15';
      const link = it.page().find(`${HERE} a[href="${href}"]`);
      if (link === null) expect.unreachable('no link');
      it.page().fire(link, 'click', { preventDefault: () => undefined });
      await it.settle();
      expect(it.stage().nav.sheet()).toEqual({ name: 'link', href });
      it.stage().nav.close();
      await it.settle();
    });

    test('a part folds to its name, and stays so', async () => {
      const goal = () => it.button('Goal');
      expect(goal()?.getAttribute('aria-expanded')).toBe('true');
      expect(here()).toContain('The cart total is wrong');
      await it.press('Goal');
      expect(goal()?.getAttribute('aria-expanded')).toBe('false');
      expect(here()).not.toContain('The cart total is wrong');
      expect(JSON.parse(it.kept.get('lol.side') ?? '').folded).toEqual(['goal']);
      await it.press('Goal');
      expect(here()).toContain('The cart total is wrong');
    });

    test('hidden it leaves the page its room, a line says how far it is, and a key brings it back', async () => {
      const button = () => it.button('What changed here (Alt Shift G)');
      expect(button()?.getAttribute('aria-pressed')).toBe('true');
      await it.press('What changed here (Alt Shift G)');
      expect(it.page().find(HERE)).toBeNull();
      expect(button()?.getAttribute('aria-pressed')).toBe('false');
      expect(JSON.parse(it.kept.get('lol.side') ?? '').isHidden).toBe(true);
      // Then the line over the transcript has the way to it, over the page.
      await it.press('The invoice keeps the price of its day');
      await it.until(() => it.page().find('dialog') !== null);
      expect(it.stage().nav.sheet()).toEqual({ name: 'about' });
      await it.until(() => it.text('dialog').includes('Changes'));
      expect(it.text('dialog')).toContain('About this task');
      expect(it.text('dialog')).toContain('To do4 of 7');
      expect(task.hold('G').defaultPrevented).toBe(true);
      await it.until(() => it.page().find('dialog') === null);
      expect(it.stage().nav.sheet()).toBeUndefined();
      task.hold('G');
      await it.until(() => it.page().find(HERE) !== null);
      expect(button()?.getAttribute('aria-pressed')).toBe('true');
      // Over something else it waits. That opens once the browser has gone back from the sheet before.
      it.stage().nav.open({ name: 'keys' });
      await it.until(() => it.stage().nav.sheet()?.name === 'keys');
      expect(task.hold('G').defaultPrevented).toBe(true);
      await it.settle();
      expect(it.page().find(HERE)).not.toBeNull();
      it.stage().nav.close();
      await it.settle();
    });

    test('it goes along with the terminal in front, wherever that one goes', async () => {
      const asked = () => it.asked('files.changed').at(-1);
      it.stage().nav.go({ at: 'session', session: TASK, tab: SHELL }, { replace: true });
      await it.settle();
      it.stage().set(SHELL, { dir: '/home/me/workspace/acme/api' });
      await it.until(() => here().includes('main'));
      expect(asked()).toEqual({ box: 'home/box-1', dir: '/home/me/workspace/acme/api' });
      expect(here()).toContain('Nothing changed since the last commit');
      // What the task's pull request says is of another repository.
      expect(here()).not.toContain('#15');
      it.stage().set(SHELL, { dir: '/home/me' });
      await it.until(() => here().includes('No repository here'));
      expect(here()).not.toContain('Changes');
      expect(here()).toContain('To do4 of 7');
      it.stage().nav.go({ at: 'session', session: TASK }, { replace: true });
      await it.until(() => here().includes('#15'));
    });

    test('until the server was asked, the pull request lol tells of stands at the branch', async () => {
      const waits = Promise.withResolvers<null>();
      it.stage().answer('repo.pr', () => waits.promise);
      says(it, [], {
        repo: {
          ...{ root: SHOP, branch: 'fix/other', commit: 'a1', upstream: null },
          ...{ ahead: 0, behind: 0 },
        },
      });
      it.stage().set(TASK, { prs: [{ number: 14, state: 'open', title: 'checkout' }] });
      it.stage().nav.go({ at: 'fleet' });
      await it.settle();
      it.stage().nav.go({ at: 'session', session: TASK });
      await it.until(() => here().includes('fix/other'));
      expect(here()).toContain('fix/other#14 checkout open');
      waits.resolve(null);
      await it.until(() => !here().slice(0, here().indexOf('Changes')).includes('#14'));
    });

    test('the same number in another repository is another pull request, and stays in the list', async () => {
      const url = 'https://github.com/acme/shop/pull/14';
      it.stage().answer('repo.pr', () => ({ number: 14, state: 'open', title: 'cart', url }));
      says(it, [], {
        repo: {
          ...{ root: SHOP, branch: 'fix/cart', commit: 'a2', upstream: null },
          ...{ ahead: 0, behind: 0 },
        },
      });
      const list = () => here().slice(here().indexOf('Changes'));
      const other = { number: 14, state: 'open', title: 'guide', repo: 'acme/docs' };
      it.stage().nav.go({ at: 'fleet' });
      await it.settle();
      it.stage().nav.go({ at: 'session', session: TASK });
      await it.until(() => here().includes('fix/cart#14 cart open'));
      const prs = [{ number: 14, state: 'open', url }, other];
      it.stage().push(TASK, at([{ t: 'prs', prs }], later));
      await it.settle();
      // The branch's own stands above, once.
      expect(list().match(/#14/g)).toHaveLength(1);
      expect(list()).toContain('acme/docs#14guide');
    });
  },
  { globals: task.globals, media: WIDE },
);

describeStage(
  'shells',
  (it) => {
    const here = (): string => it.text(HERE);

    test('beside terminals there is only what changed', async () => {
      await it.until(() => here().includes('No repository here'));
      it.stage().set('home/9', { dir: SHOP });
      says(it, [{ name: 'a.ts', state: 'new' }]);
      await it.until(() => here().includes('a.ts'));
      expect(here()).not.toContain('Goal');
    });

    test('what only a person can settle is first, and says so', async () => {
      says(
        it,
        [
          { name: 'a.ts', state: 'changed', added: 1, removed: 1 },
          { name: 'z.ts', state: 'changed', isConflict: true, added: 9, removed: 9 },
        ],
        {
          repo: {
            root: SHOP,
            branch: null,
            commit: '4c1d9e2',
            upstream: null,
            ahead: 0,
            behind: 0,
          },
        },
      );
      it.stage().set('home/9', { dir: `${SHOP}/src` });
      await it.until(() => here().includes('conflict'));
      const rows = [...it.page().all(`${HERE} [data-row]`)].map((row) => row.textContent);
      expect(rows[0]).toContain('z.ts');
      expect(rows[0]).toEndWith('conflict ');
      // A commit and no branch: nobody opened a pull request of that.
      expect(here()).toContain('Detached at 4c1d9e2');
      expect(it.asked('repo.pr')).toEqual([]);
    });

    test('of very many the first are drawn, and all when somebody asks', async () => {
      const files = Array.from({ length: 640 }, (_, n) => ({ name: `f${n}.ts`, state: 'new' }));
      says(it, files, { more: true });
      it.stage().set('home/9', { dir: `${SHOP}/many` });
      await it.until(() => here().includes('Show all 640'));
      const drawn = (): number => it.page().all(`${HERE} [data-row]`).length;
      expect(drawn()).toBe(200);
      expect(here()).toContain('640+');
      expect(here()).toContain('More has changed than is listed here.');
      await it.press('Show all 640');
      expect(drawn()).toBe(640);
      expect(it.button('Show all 640')).toBeUndefined();
    });

    test('a refusal of git is told in its words, and the terminals stay', async () => {
      it.stage().answer('files.changed', () => {
        throw it.stage().refuse({ code: 'box_failed', message: 'fatal: bad index file' });
      });
      it.stage().set('home/9', { dir: `${SHOP}/broken` });
      await it.until(() => here().includes('fatal: bad index file'));
      expect(here()).not.toContain('Nothing changed');
      expect(it.text('main header')).toContain('box-2');
    });

    test('should it break, it says so in its place, and the terminals go on', async () => {
      // The store lets nothing like it in. Should it one day, this is what is left.
      const said = spyOn(globalThis, 'reportError').mockImplementation(() => undefined);
      says(it, [{ name: 'a.ts', state: 'new' }, { name: undefined }]);
      it.stage().set('home/9', { dir: `${SHOP}/odd` });
      await it.until(() => here().includes('This part of the page did not load.'));
      expect(String(said.mock.calls[0]?.[0])).toContain('TypeError');
      said.mockRestore();
      expect(it.page().find('main [data-pane="home/9"]')).not.toBeNull();
      expect(it.text('aside')).toContain('box-2');
    });
  },
  { globals: browser().globals, media: WIDE },
);

describeStage(
  'shells-phone',
  (it) => {
    test('on a phone the button in the head lays it over the page', async () => {
      it.stage().set('home/9', { dir: SHOP });
      says(it, [{ name: 'a.ts', state: 'new' }]);
      await it.until(() => it.button('What changed here (Alt Shift G)') !== undefined);
      expect(it.page().find(HERE)).toBeNull();
      // Nobody looks: git is not asked.
      expect(it.asked('files.changed')).toEqual([]);
      expect(
        it.button('What changed here (Alt Shift G)')?.getAttribute('aria-pressed') ?? null,
      ).toBeNull();
      await it.press('What changed here (Alt Shift G)');
      await it.until(() => it.text('dialog').includes('a.ts'));
      await it.press('Close');
      await it.until(() => it.page().find('dialog') === null);
      expect(it.stage().nav.sheet()).toBeUndefined();
    });
  },
  { globals: browser().globals },
);

describeStage(
  'task-long',
  (it) => {
    const here = (): string => it.text(HERE);

    test('of a long list what is done and what is far off is a line each', async () => {
      await it.until(() => here().includes('42 done'));
      expect(here()).toContain('42 of 60');
      expect(here()).not.toContain('The cart keeps its price (part 1)');
      await it.press('42 done');
      expect(here()).toContain('The cart keeps its price (part 1)');
      await it.press('10 more');
      expect(here()).toContain('(part 4)');
    });

    test('many pull requests: the open ones, and the rest as one line', async () => {
      const merged = [1, 2, 3, 4, 5].map((number) => ({
        number,
        title: `n${number}`,
        state: 'merged',
      }));
      const open = { number: 9, state: 'open', url: 'javascript:alert(1)' };
      const push = async (prs: readonly object[]): Promise<void> => {
        it.stage().push('home/8', at([{ t: 'prs', prs: prs as never }], later));
        await it.settle();
      };
      await push([...merged, { number: 6, state: 'closed' }, open]);
      expect(here()).toContain('#9open');
      expect(here()).toContain('6 merged or closed');
      expect(here()).not.toContain('#1n1');
      expect(
        it
          .page()
          .all(`${HERE} a`)
          .some((a) => a.getAttribute('href')?.startsWith('javascript')),
      ).toBe(false);
      await push([...merged, { number: 6, state: 'merged' }]);
      await it.press('6 merged');
      expect(here()).toContain('#1n1merged');
    });

    test('agents of a run stand there while they work', async () => {
      it.stage().push(
        'home/8',
        at([agent('w7', 'start'), call('c', 'read', { path: 'a.ts' }, 'w7')], later),
      );
      await it.settle();
      expect(here()).toContain('w7Reads a.ts');
      it.stage().push('home/8', at([result('c', true, 'ok', 'w7'), agent('w7', 'done')], later));
      await it.settle();
      expect(here()).not.toContain('w7');
    });
  },
  { media: WIDE },
);
