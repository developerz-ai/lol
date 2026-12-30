// A browser test as a search for races: `SHAKE=7 bunx x test e2e --filter deck/deck.e2e`, and on with
// other numbers. A busy machine hardly finds one: it slows the page and the test alike. This moves
// them apart: now and then a pause before the test's next step, answers of the hub and messages of
// a relay that come late, in their order, and a page whose script is held up a few milliseconds at
// a time, so that what it does in several turns can be met in the middle.
import { e2eBrowser } from '@ultimat3/testing';

/** The same numbers for the same seed, here and in the page. */
const dice = (seed: number): (() => number) => {
  let at = seed;
  return () => {
    at = (at * 48_271) % 2_147_483_647;
    return at / 2_147_483_647;
  };
};

/** Runs in the page, before its own script: nothing from out here is there. */
const inPage = (roll: () => number): void => {
  const sleep = (ms: number) => new Promise<void>((go) => setTimeout(go, ms));
  const late = (): number => roll() * (roll() < 0.9 ? 60 : 600);
  const holdUp = (): void => {
    const end = performance.now() + (roll() < 0.5 ? roll() * 25 : 0);
    while (performance.now() < end);
    setTimeout(holdUp, roll() * 3);
  };
  holdUp();
  const { fetch: ask, WebSocket: Socket } = window;
  const slowly = async (...given: Parameters<typeof fetch>): Promise<Response> => {
    const answer = await ask(...given);
    await sleep(late());
    return answer;
  };
  window.fetch = Object.assign(slowly, ask);
  window.WebSocket = class extends Socket {
    constructor(url: string | URL) {
      super(url);
      let turn = Promise.resolve();
      for (const name of ['open', 'message', 'close']) {
        const set = (hear: (event: Event) => void): void =>
          this.addEventListener(name, (event) => {
            const ms = roll() < 0.12 ? late() : 0;
            turn = turn.then(() => (ms > 0 ? sleep(ms) : undefined)).then(() => hear(event));
          });
        Object.defineProperty(this, `on${name}`, { set });
      }
    }
  };
};

/** `seed`: 0 leaves the test as it is. The machine's own timing stays: a red one may pass again. */
export const shaking = (seed: number) => {
  const roll = dice(seed);
  return {
    /** Before the first page is opened. */
    pages: async (): Promise<void> => {
      if (seed === 0) return;
      const { session } = e2eBrowser();
      await session.addInitScript(`(${inPage})((${dice})(${seed} * 1000 + history.length))`);
    },
    /** Before each step of the test. */
    step: async (): Promise<void> => {
      if (seed !== 0 && roll() < 0.6) await Bun.sleep(roll() * 400);
    },
  };
};
