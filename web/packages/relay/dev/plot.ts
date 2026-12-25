// What a scripted lol does, beat by beat, as a real run would tell it.
import type { Pr, Question, TodoItem } from '@web/protocol';
import type { Told } from './journal';

/** After `wait` milliseconds, `tell`; `ask` waits for an answer and gives it back. */
export interface Beat {
  readonly wait: number;
  readonly tell?: Told;
  readonly ask?: readonly Question[];
}

type Plot = Generator<Beat, void, readonly number[]>;

interface Chapter {
  readonly title: string;
  readonly say: string;
  readonly files: readonly string[];
  readonly test: string;
  readonly after: string;
  readonly ask?: readonly Question[];
}

const CHAPTERS: readonly Chapter[] = [
  {
    title: 'Find where the total is computed',
    say: 'I start with the basket: the total on the page and the one that is charged come from two places, and they round differently.',
    files: ['src/basket/total.ts', 'src/checkout/charge.ts'],
    test: 'bun test src/basket',
    after: 'Both now go through `priceOf`, so what is shown is what is charged.',
  },
  {
    title: 'Let a customer change an order',
    say: 'Next is the order page. An order can change until it is packed, so the server has to say no after that, not only the button.',
    files: ['src/orders/edit.ts', 'src/orders/policy.ts', 'src/orders/page.tsx'],
    test: 'bun test src/orders',
    after:
      'The refusal is in `policy.ts`, and the page shows its reason:\n\n```ts\nexport const canEdit = (order: Order) =>\n  order.packedAt === null ? ok : no("packed");\n```',
    ask: [
      {
        q: 'What happens to a paid order when the new total is lower?',
        options: ['Refund the difference at once', 'Keep it as credit', 'Ask the customer'],
        why: 'The payment provider takes a fee for each refund.',
      },
      {
        q: 'Should the change send a mail?',
        options: ['Yes, one with the new total', 'No'],
      },
    ],
  },
  {
    title: 'Tests for both paths',
    say: 'Now the tests: the refused change first, then the one that goes through, then a refund that fails halfway.',
    files: ['src/orders/edit.test.ts'],
    test: 'bun test src/orders src/checkout',
    after: 'A failed refund leaves the order as it was. That was not so before; the test found it.',
  },
  {
    title: 'Pull request',
    say: 'Everything is green here, so I open the pull request and wait for the checks.',
    files: ['CHANGELOG.md'],
    test: 'bun run verify',
    after: 'The checks passed and it is merged.',
  },
];

const models = {
  main: 'openrouter/anthropic/claude-opus-5-6',
  worker: ['openrouter/z-ai/glm-5.4'],
  explore: 'openrouter/z-ai/glm-5.4',
  judge: 'openrouter/anthropic/claude-opus-5-6',
  plan: 'openrouter/anthropic/claude-opus-5-6',
};

export const MAIN = models.main;

function* speak(agent: string, text: string): Plot {
  for (const delta of text.match(/\S+\s*|\n+/g) ?? []) {
    yield { wait: 45, tell: { t: 'text', agent, delta } };
  }
  yield { wait: 60, tell: { t: 'text', agent, delta: '\n\n' } };
}

/** Counts through the run, for the status line. */
class Meter {
  private calls = 0;
  tokens = 0;
  subs = 0;
  cost = 0;
  elapsed = 0;

  constructor(private readonly expected: number) {}

  id(): string {
    this.calls += 1;
    return `call_${this.calls}`;
  }

  get eta(): number {
    return Math.max(20, Math.round(this.expected - this.elapsed));
  }

  spend(tokens: number, sub = false): void {
    this.tokens += tokens;
    if (sub) this.subs += tokens;
    this.cost += tokens * 0.0000012;
  }
}

function* tool(
  meter: Meter,
  agent: string,
  name: string,
  args: Readonly<Record<string, unknown>>,
  summary: string,
  takes: number,
  ok = true,
): Plot {
  const id = meter.id();
  yield { wait: 250, tell: { t: 'tool', agent, id, name, args } };
  yield { wait: takes, tell: { t: 'tool_result', agent, id, ok, summary } };
}

const list = (titles: readonly string[], done: number): readonly TodoItem[] =>
  titles.map((text, index) => ({
    text,
    state: index < done ? 'done' : index === done ? 'in_progress' : 'pending',
    ...(index > 0 ? { pr: 'Let a customer change an order' } : {}),
  }));

function* helper(meter: Meter, number: number, files: readonly string[]): Plot {
  const id = `w${number}`;
  const model = models.worker[0] ?? '';
  yield { wait: 200, tell: { t: 'agent', id, role: 'worker', state: 'start', files, model } };
  for (const path of files) {
    yield* tool(meter, id, 'read', { path }, `${40 + path.length * 3} lines`, 500);
    yield* tool(meter, id, 'edit', { path }, '+18 -6', 700);
    meter.spend(4_200, true);
  }
  yield* speak(id, 'Done: the types hold and nothing else imports the old function.');
  yield { wait: 200, tell: { t: 'agent', id, role: 'worker', state: 'done', files, model } };
}

export interface PlotOptions {
  readonly goal: string;
  /** How often the chapters come: 1 is a run of some minutes. */
  readonly rounds: number;
  readonly asks: boolean;
  /** lol cannot say how long it takes: percent comes from the todo list. */
  readonly noEta?: boolean;
  /** The todo list gets longer on the way, as more turns up. */
  readonly grows?: boolean;
}

/** Seconds a chapter takes, as the run itself reckons. */
const LOOKING = 45;
const DOING = 105;

export function* plotOf({ goal, rounds, asks, noEta, grows }: PlotOptions): Plot {
  const chapters = Array.from({ length: rounds }, () => CHAPTERS).flat();
  const titles = chapters.map((chapter, index) =>
    index < CHAPTERS.length
      ? chapter.title
      : `${chapter.title} (part ${Math.floor(index / CHAPTERS.length) + 1})`,
  );
  const meter = new Meter(chapters.length * (LOOKING + DOING));
  const known = (done: number) => (grows ? titles.slice(0, done + 3) : titles);
  let prs: Pr[] = [];
  const status = (done: number): Told => ({
    t: 'status',
    tokens: meter.tokens,
    tokens_subs: meter.subs,
    cost_usd: Number(meter.cost.toFixed(4)),
    eta_s: noEta ? null : meter.eta,
    eta_range_s: noEta ? null : Math.round(meter.eta / 4),
    prs: [prs.filter((pr) => pr.state === 'merged').length, prs.length],
    progress: [done, known(done).length],
  });

  yield { wait: 0, tell: { t: 'say', text: goal } };
  yield { wait: 150, tell: { t: 'state', state: 'working' } };
  yield { wait: 100, tell: { t: 'session', id: '1842', models } };
  yield { wait: 400, tell: { t: 'todo', items: list(known(0), 0) } };

  for (const [index, chapter] of chapters.entries()) {
    yield* speak('main', chapter.say);
    yield* tool(
      meter,
      'main',
      'grep',
      { pattern: 'total', path: 'src' },
      '14 matches in 5 files',
      600,
    );
    for (const path of chapter.files) {
      yield* tool(meter, 'main', 'read', { path }, `${60 + path.length * 4} lines`, 400);
    }
    meter.spend(9_800);
    meter.elapsed += LOOKING;
    yield { wait: 100, tell: status(index) };
    if (asks && chapter.ask !== undefined && index < CHAPTERS.length) {
      const picks = yield { wait: 800, ask: chapter.ask };
      const first = chapter.ask[0]?.options[picks[0] ?? 0] ?? '';
      yield* speak('main', `${first}: I build it that way.`);
    }
    if (chapter.files.length > 1) yield* helper(meter, index + 1, chapter.files);
    yield* tool(meter, 'main', 'bash', { command: chapter.test }, '1 fail, 41 pass', 1_800, false);
    yield* speak('main', 'One test still expects the old rounding. It is the test that is wrong.');
    yield* tool(meter, 'main', 'edit', { path: chapter.files[0] ?? '' }, '+4 -4', 500);
    yield* tool(meter, 'main', 'bash', { command: chapter.test }, '42 pass', 1_800);
    meter.spend(12_400);
    meter.elapsed += DOING;
    const number = 41 + Math.floor(index / CHAPTERS.length);
    const title = 'Let a customer change an order';
    const url = `https://github.com/acme/shop/pull/${number}`;
    const step = index % CHAPTERS.length;
    if (step === 1) prs = [...prs, { number, title, url, state: 'open' }];
    if (step === 3) prs = prs.map((pr) => (pr.number === number ? { ...pr, state: 'merged' } : pr));
    if (step === 1 || step === 3) yield { wait: 300, tell: { t: 'prs', prs } };
    yield* speak('main', chapter.after);
    yield { wait: 200, tell: { t: 'todo', items: list(known(index + 1), index + 1) } };
    yield {
      wait: 50,
      tell: {
        t: 'usage',
        agent: 'main',
        model: MAIN,
        in: 22_000,
        out: 1_400,
        cache_read: 19_500,
        cache_write: 1_100,
        cost_usd: 0.031,
      },
    };
    yield { wait: 50, tell: status(index + 1) };
  }

  yield { wait: 900, tell: { t: 'judge', verdict: 'met', gaps: [] } };
  const report = [
    'A customer can change an order until it is packed.',
    '',
    '- **Changed**: `src/orders/edit.ts`, `src/orders/policy.ts`, the order page.',
    '- **Verified**: `bun run verify` is green, 42 tests, 9 of them new.',
    '- **Found on the way**: the page and the charge rounded differently; both use `priceOf` now.',
  ].join('\n');
  yield {
    wait: 300,
    tell: {
      t: 'done',
      state: 'done',
      report,
      measured: {
        elapsed_s: meter.elapsed,
        tokens: meter.tokens,
        tokens_subs: meter.subs,
        cost_usd: Number(meter.cost.toFixed(4)),
        verified: ['bun run verify'],
        failed: [],
        unknown: [],
        prs,
      },
    },
  };
  yield { wait: 50, tell: { t: 'state', state: 'done' } };
}

/** A plain line: said back in a few words, without a run. */
export function* replyTo(text: string): Plot {
  yield { wait: 0, tell: { t: 'say', text } };
  yield { wait: 150, tell: { t: 'state', state: 'working' } };
  yield* speak('main', `You wrote: "${text.slice(0, 200)}". I look at the code first.`);
  const meter = new Meter(20);
  yield* tool(meter, 'main', 'bash', { command: 'git status --short' }, 'clean', 700);
  yield* speak(
    'main',
    'The tree is clean, so there is nothing half done here. What should change?',
  );
  yield { wait: 100, tell: { t: 'done', state: 'done', report: '' } };
  yield { wait: 50, tell: { t: 'state', state: 'idle' } };
}
