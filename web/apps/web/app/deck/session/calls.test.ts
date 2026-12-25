import { describe, expect, test } from 'bun:test';
import type { ToolCall } from './blocks';
import {
  bare,
  type Deed,
  deedOf,
  detailOf,
  outcomeOf,
  short,
  subjectOf,
  sumUp,
  wentWrong,
} from './calls';

let made = 0;
const call = (
  name: string,
  args: ToolCall['args'] = {},
  rest: Partial<ToolCall> = {},
): ToolCall => ({
  key: `k${made++}`,
  name,
  args,
  at: 1000,
  state: 'ok',
  summary: '',
  endedAt: 1500,
  ...rest,
});
const bash = (command: string, summary = 'exit=0 (12 ms)'): ToolCall =>
  call('bash', { command }, { summary });

describe('deedOf', () => {
  const commands: readonly (readonly [string, Deed])[] = [
    ['', 'run'],
    ['./deploy.sh', 'run'],
    ['cd /srv/app && bun test ./src', 'test'],
    ['CI=1 heavy bin/test --changed', 'test'],
    ['timeout 90 npx vitest run', 'test'],
    ['bunx biome check . && bun test', 'check'],
    ['bunx tsc --noEmit', 'check'],
    ['git commit -m "add tests"', 'git'],
    ['git status --short', 'git'],
    ['gh pr view 7', 'git'],
    ['cmake --build build', 'build'],
    ['rg total src', 'search'],
    ['sed -n 1,20p src/a.ts', 'read'],
  ];
  for (const [command, deed] of commands) {
    test(`${command || 'nothing'} is ${deed}`, () => {
      expect(deedOf({ name: 'bash', args: { command } })).toBe(deed);
    });
  }

  test('a tool nobody knows is something else', () => {
    expect(deedOf({ name: 'mcp', args: {} })).toBe('other');
    expect(deedOf({ name: 'pr_write', args: {} })).toBe('pr');
    expect(deedOf({ name: 'pr_write', args: { action: 'create' } })).toBe('prOpen');
    expect(deedOf({ name: 'pr_write', args: { action: 'merge' } })).toBe('prMerge');
  });

  test('a command whose arguments are broken still has a kind', () => {
    expect(deedOf({ name: 'bash', args: { command: 7 } })).toBe('run');
  });
});

describe('subjectOf', () => {
  const dir = '/home/me/workspace/acme/shop';
  test('a path from the directory on, a command without its frame', () => {
    expect(subjectOf(call('read', { path: `${dir}/src/a.ts` }), dir)).toBe('src/a.ts');
    expect(subjectOf(call('edit', { paths: 'src/**' }), dir)).toBe('src/**');
    expect(subjectOf(bash(`cd ${dir} && bun test\necho done`), dir)).toBe('bun test');
    expect(short('/etc/hosts', dir)).toBe('/etc/hosts');
    expect(short('/etc/hosts', '')).toBe('/etc/hosts');
    expect(short('/home/me/workspace/acme/api/src/a.ts', dir)).toBe('…/api/src/a.ts');
  });

  test('each tool names what it was given', () => {
    const cases: readonly (readonly [string, ToolCall['args'], string])[] = [
      ['grep', { pattern: 'total' }, 'total'],
      ['grep', { refs: 'cartTotal' }, 'cartTotal'],
      ['web', { urls: ['https://example.com', 7], queries: ['vat'] }, 'https://example.com, vat'],
      ['task', { prompt: 'Fix the cart.\nMore.' }, 'Fix the cart.'],
      ['task', { role: 'explore' }, 'explore'],
      ['send', { to: 'worker:a', text: 'stop' }, 'worker:a: stop'],
      ['pr', { action: 'wait', pr: 7 }, '#7'],
      ['pr', {}, ''],
      ['pr_write', { action: 'create', title: 'Cart' }, 'Cart'],
      ['skill', { name: 'release' }, 'release'],
      ['mcp', { server: 'db', limit: 3 }, 'db'],
      ['todo', { items: [] }, 'todo'],
    ];
    for (const [name, args, subject] of cases) {
      expect(subjectOf(call(name, args), dir)).toBe(subject);
    }
  });

  test('what only frames a command goes, however deep', () => {
    expect(bare('cd "/a b" && FOO="x y" sudo timeout 5 make')).toBe('make');
    expect(bare('make cd')).toBe('make cd');
  });
});

describe('outcomeOf and wentWrong', () => {
  test('a command that ends badly went wrong, also when the tool says ok', () => {
    const red = bash('make test', 'exit=2 (4100 ms)');
    expect(wentWrong(red)).toBe(true);
    expect(outcomeOf(red)).toEqual({ exit: 2, lines: null, seconds: 4, said: '' });
  });

  test('a search without a hit did not', () => {
    expect(wentWrong(bash('rg nothing', 'exit=1 (3 ms)'))).toBe(false);
    expect(wentWrong(bash('rg "(" .', 'exit=2 (3 ms)'))).toBe(true);
    expect(wentWrong(bash('ls'))).toBe(false);
    expect(wentWrong(bash('sleep 1', 'started bg_1'))).toBe(false);
    expect(wentWrong(call('bash', { command: 'x' }, { state: 'runs' }))).toBe(false);
  });

  test('a refused tool says why', () => {
    const refused = call('edit', {}, { state: 'failed', summary: 'old is not in the file' });
    expect(outcomeOf(refused)).toMatchObject({ exit: null, said: 'old is not in the file' });
    expect(wentWrong(refused)).toBe(true);
  });

  test('an edit has its lines; a call that runs has no time yet', () => {
    expect(outcomeOf(call('edit', {}, { summary: 'ok: 2 edits, +5 −1' })).lines).toEqual([5, 1]);
    expect(outcomeOf(call('read', {}, { state: 'runs', endedAt: null })).seconds).toBeNull();
    expect(outcomeOf(call('web', {}, { endedAt: 9000 })).seconds).toBe(8);
  });
});

describe('sumUp', () => {
  test('files once, calls each, in the order they came', () => {
    const burst = [
      call('read', { path: 'a' }),
      call('read', { path: 'a' }),
      bash('bun test'),
      call('read', { path: 'b' }),
      bash('cat c'),
      call('todo'),
    ];
    expect(sumUp(burst)).toEqual([
      { deed: 'read', count: 3 },
      { deed: 'test', count: 1 },
    ]);
  });

  test('small things show when there is nothing else', () => {
    expect(sumUp([call('todo'), call('todo')])).toEqual([{ deed: 'list', count: 2 }]);
    expect(sumUp([])).toEqual([]);
  });
});

describe('detailOf', () => {
  test('a command whole, a change as lines, anything else by field', () => {
    expect(detailOf(bash('a\nb'))).toEqual({ is: 'command', text: 'a\nb' });
    expect(detailOf(call('write', { content: 'x\ny' }))).toEqual({
      is: 'change',
      lines: [
        { sign: '+', text: 'x' },
        { sign: '+', text: 'y' },
      ],
    });
    expect(detailOf(call('edit', { edits: [{ old: 'a', new: 'b' }, null, { new: 'c' }] }))).toEqual(
      {
        is: 'change',
        lines: [
          { sign: '-', text: 'a' },
          { sign: '+', text: 'b' },
          { sign: '+', text: 'c' },
        ],
      },
    );
    expect(detailOf(call('edit', { edits: 'broken' }))).toMatchObject({ is: 'fields' });
    expect(detailOf(call('web', { urls: ['u'], max: 3 }))).toEqual({
      is: 'fields',
      fields: [
        ['urls', '["u"]'],
        ['max', '3'],
      ],
    });
  });
});
