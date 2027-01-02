// The deck in a real browser over a made-up relay: how the `*.e2e.test.ts` begin that need no real one.
//
// All files of a run share the hub and its one person, and a relay that somebody joined stays on the
// account when its file is through. Its tasks have the same addresses as those of the next one, and
// a line says that it does not answer: seconds later, and it pushes the page down. So `signIn`
// takes them all off the account.
import { actionPath } from '@ultimat3/core/page';
import { afterAll, allowHost, expect, type PageLike } from '@ultimat3/testing';
import { startFake } from '../../../packages/relay/dev/fake-relay';

export interface Hand {
  /** What a test knows is in the script: the page takes a function as it is written. */
  readonly run: <T>(script: string) => Promise<T>;
  /** Waits until this is so on the page. */
  readonly until: (what: string) => Promise<void>;
}

export const handOn = (page: PageLike, limitMs = 4_000): Hand => {
  const run = <T>(script: string) => page.evaluate(new Function(`return (${script})`) as () => T);
  return {
    run,
    until: async (what) => {
      // `Date` stands still in a test.
      const end = performance.now() + limitMs;
      while (!(await run<boolean>(`Boolean(${what})`).catch(() => false))) {
        if (performance.now() > end) {
          const there = await run<string>(
            `location.hash + ' ' + (document.querySelector('dialog') ?? document.body).innerText.slice(0, 300)`,
          ).catch(String);
          expect.unreachable(`never: ${what}; there is: ${there}`);
        }
        await Bun.sleep(50);
      }
    },
  };
};

/** Signs in, to a deck that knows no relay. */
export const signIn = async (page: PageLike, { run, until }: Hand): Promise<void> => {
  await page.goto('/auth/sso/github');
  await until(`location.pathname === '/deck'`);
  const refused = await run<readonly number[]>(`(async () => {
    const ask = (path, input) => {
      const headers = { 'content-type': 'application/json' };
      return fetch(path, { method: 'POST', headers, body: JSON.stringify(input) });
    };
    const answers = [await ask('${actionPath('deckStart')}', {})];
    const { relays = [] } = await answers[0].json();
    for (const { id } of relays) answers.push(await ask('${actionPath('relayRemove')}', { id }));
    return answers.filter(({ ok }) => !ok).map(({ status }) => status);
  })()`);
  expect(refused).toEqual([]);
  await page.goto('/deck');
};

/** Joins the relay at this port, as somebody with its link does. */
export const join = async ({ run, until }: Hand, port: number): Promise<void> => {
  allowHost(`127.0.0.1:${port}`);
  await run(`location.hash = '#/join/${encodeURIComponent(`http://127.0.0.1:${port}`)}~x'`);
  await until(`document.body.innerText.includes(':${port}')`);
  await run(`document.querySelector('h2 ~ div button').click()`);
};

/**
 * For a file with one relay for all its cases: what opens the deck over it. `pace`: of what lol
 * writes, 0 for without a pause.
 */
export const overFake = (pace: number): ((page: PageLike) => Promise<Hand>) => {
  let relay: ReturnType<typeof startFake> | undefined;
  afterAll(() => relay?.stop());
  return async (page) => {
    const hand = handOn(page);
    if (relay === undefined) {
      relay = startFake({ port: 0, scenario: 'busy', join: false, pace });
      await signIn(page, hand);
      await join(hand, relay.port);
    } else {
      await page.goto('/deck');
      // Each case has a window nobody was in before: it would open where the last one left it.
      await hand.run(`sessionStorage.removeItem('lol.files')`);
    }
    return hand;
  };
};
