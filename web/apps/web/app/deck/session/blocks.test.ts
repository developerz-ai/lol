// What stands in a transcript and beside it, as a browser draws it.
import { expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';
import { agent, at, call, result, words } from './sample';

const later = 1_766_660_000_000;
const DAY = 24 * 3_600_000;

const MARKDOWN = `# Findings

See [the page](https://example.com/a), [not this](javascript:alert(1)) and *this* or ~~that~~.
![a picture](https://example.com/x.png)

### Next

> quoted

- [x] one
- [ ] two

  with a second paragraph

---

\`\`\`ts
const a = 1;
\`\`\`
`;

const clipboard = { writeText: async (_: string): Promise<void> => undefined };

describeStage(
  'task-works',
  (it) => {
    const show = async (...events: Parameters<typeof at>[0]): Promise<void> => {
      it.stage().push('home/1', at(events, later));
      await it.settle();
    };

    test('a model’s words are text and elements; only a web page is a link', async () => {
      await it.until(() => it.text('main').includes('Runs bunx tsc'));
      await show(words(MARKDOWN));
      expect(it.text('main h3')).toBe('Findings');
      expect(it.text('main h4')).toBe('Next');
      expect(it.text('main blockquote')).toBe('quoted');
      expect(it.text('main')).toContain('not this');
      const links = it
        .page()
        .all('main a')
        .map((link) => link.getAttribute('href') ?? '');
      expect(links).toContain('https://example.com/a');
      expect(links).toContain('https://example.com/x.png');
      expect(links.some((href) => href.startsWith('javascript:'))).toBe(false);
      // Loaded, a picture would tell its host who reads this.
      expect(it.page().find('main img') === null).toBe(true);
      expect(
        it
          .page()
          .all('main input[type="checkbox"]')
          .map((box) => box.checked),
      ).toEqual([true, false]);
    });

    test('a block of code is copied; a browser that says no is told', async () => {
      const copied: string[] = [];
      clipboard.writeText = async (text) => void copied.push(text);
      await it.press('Copy');
      expect(copied).toEqual(['const a = 1;']);
      expect(it.button('Copied') === undefined).toBe(false);
      clipboard.writeText = () =>
        Promise.reject(it.stage().refuse({ code: 'denied', message: 'Not allowed.' }));
      await it.press('Copied');
      expect(it.text()).toContain('Not allowed.');
    });

    test('answers, the judge’s gaps and another day stand in small', async () => {
      await show(
        {
          t: 'answered',
          answers: [
            { q: 'Which host?', answer: 'Pages', by_user: false },
            { q: 'Redirect?', answer: 'Yes', by_user: true },
          ],
        },
        { t: 'judge', verdict: 'not_met', gaps: ['no test for the refund'] },
        { t: 'judge', verdict: 'not_met', gaps: [], wait: true },
        { t: 'park', until: new Date(later + 2 * DAY).toISOString() },
        { t: 'wait', provider: 'zai', since: '', why: '529' },
        { t: 'wait_over', provider: 'zai', answered: false },
        { t: 'wait', provider: 'openrouter', since: '', why: '503' },
      );
      const text = it.text('main');
      expect(text).toContain("Which host?Pages lol's own pickRedirect?Yes");
      expect(text).toContain('Checked by the judge: not done yet.no test for the refund');
      expect(text).toContain('The judge waits for what still runs.');
      expect(text).toContain('Out of fuel until Dec 27');
      expect(text).toContain('zai did not answer (529).');
      expect(text).toContain('openrouter does not answer (503).');
    });

    test('lol coming and going, and a new conversation, are lines too', async () => {
      const models = { main: 'm', worker: [], explore: 'e', judge: 'j', plan: 'p' };
      await show(
        { t: 'judge', verdict: 'met', gaps: [] },
        { t: 'wait', provider: 'zai', since: '', why: '529' },
        { t: 'wait_over', provider: 'zai', answered: true },
        { t: 'bye' },
        { t: 'hello', v: 1, lol: '1.9.0', cwd: '/home/me' },
        { t: 'session', id: '1', models },
        { t: 'say', text: '/clear' },
        { t: 'session', id: '2', models },
        { t: 'park', until: '' },
      );
      const text = it.text('main');
      expect(text).toContain('Checked by the judge: done.');
      expect(text).toContain('zai did not answer for 1s (529).');
      expect(text).toContain('lol was closed.');
      expect(text).toContain('lol 1.9.0 started again.');
      expect(text).toContain('A new conversation from here.');
      expect(text).toContain('Out of fuel. lol goes on by itself');
    });

    test('a run that stopped says after how long, and what failed', async () => {
      const measured = {
        elapsed_s: 600,
        tokens: 100,
        tokens_subs: 0,
        cost_usd: null,
        verified: [],
        failed: ['bun run e2e'],
        unknown: [],
        prs: [],
      };
      await show(
        { t: 'say', text: '/goal x' },
        { t: 'done', state: 'stopped', report: 'r', measured },
      );
      expect(it.text('main')).toContain('Stopped after 10m');
      expect(it.text('main')).toContain('Failedbun run e2e');
      await show(
        { t: 'say', text: '/goal y' },
        { t: 'done', state: 'paused', report: '', measured },
      );
      expect(it.text('main')).toContain('Paused after 10m');
      for (const [state, words] of [
        ['done', 'Done'],
        ['paused', 'Paused'],
        ['stopped', 'Stopped'],
      ] as const) {
        await show({ t: 'say', text: '/goal z' }, { t: 'done', state, report: '' });
        expect(it.page().all('main h2').at(-1)?.textContent).toBe(words);
      }
    });

    test('a file dropped anywhere goes along, a dropped text does not', async () => {
      const view = it.page().find('main [data-pane="agent"] > div');
      const data = { types: ['Files'], files: [new File(['x'], 'plan.md')] };
      let stopped = 0;
      const preventDefault = () => stopped++;
      const fire = async (type: string, event: object): Promise<void> => {
        it.page().fire(view, type, { preventDefault, ...event });
        await it.settle();
      };
      await fire('dragover', { dataTransfer: { types: ['text/plain'] } });
      await fire('drop', { dataTransfer: { types: ['text/plain'] } });
      expect(stopped).toBe(0);
      await fire('dragover', { dataTransfer: data });
      expect(it.text('main')).toContain('Drop it here');
      await fire('dragleave', { relatedTarget: null });
      expect(it.text('main')).not.toContain('Drop it here');
      await fire('dragover', { dataTransfer: data });
      await fire('drop', { dataTransfer: data });
      expect(stopped).toBe(3);
      expect(it.text('main')).not.toContain('Drop it here');
      expect(it.kept.get('lol.draft.home/1')).toContain('@.lol-uploads/plan.md ');
    });

    test('when its lol is gone, an agent does not go on starting', async () => {
      await show({ t: 'agent', id: 'late', role: 'explore', state: 'start', files: [], model: '' });
      expect(it.text('main')).toContain('latestarts');
      await it.press('late');
      expect(it.text('main')).toContain('Nothing seen of it yet.');
      it.stage().set('home/1', { state: 'ended' });
      await it.settle();
      expect(it.text('main')).toContain('latestopped');
    });
  },
  { globals: { navigator: { clipboard } } },
);

describeStage(
  'task-long',
  (it) => {
    test('with room for it the rail stands beside it, with what is done as one line', async () => {
      const place = '[data-pane="agent"] > div';
      await it.until(() => it.page().find(place) !== null);
      const width = async (pixels: number): Promise<void> => {
        it.page().resize(it.page().find(place) as never, { width: pixels });
        await it.settle();
      };
      // A window as wide, and a terminal beside it: by the room there is, not by the window.
      await width(600);
      expect(it.page().find('main aside')).toBeNull();
      await width(1000);
      await it.until(() => it.text('main aside').includes('42 done'));
      const rail = (): string => it.text('main aside');
      expect(rail()).toContain('42 of 60');
      expect(rail()).not.toContain('The cart keeps its price (part 1)');
      await it.press('42 done');
      expect(rail()).toContain('The cart keeps its price (part 1)');
      await it.press('10 more');
      expect(rail()).toContain('(part 4)');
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
      expect(it.text('main aside')).toContain('#9open');
      expect(it.text('main aside')).toContain('6 merged or closed');
      expect(it.text('main aside')).not.toContain('#1n1');
      expect(
        it
          .page()
          .all('main aside a')
          .some((a) => a.getAttribute('href')?.startsWith('javascript')),
      ).toBe(false);
      await push([...merged, { number: 6, state: 'merged' }]);
      await it.press('6 merged');
      expect(it.text('main aside')).toContain('#1n1merged');
    });

    test('agents of a run stand there while they work', async () => {
      it.stage().push(
        'home/8',
        at([agent('w7', 'start'), call('c', 'read', { path: 'a.ts' }, 'w7')], later),
      );
      await it.settle();
      expect(it.text('main aside')).toContain('w7Reads a.ts');
      it.stage().push('home/8', at([result('c', true, 'ok', 'w7'), agent('w7', 'done')], later));
      await it.settle();
      expect(it.text('main aside')).not.toContain('w7');
    });
  },
  // The room is counted in letters, and the micro-DOM has no styles to ask.
  { globals: { getComputedStyle: () => ({ fontSize: '16px' }) } },
);
