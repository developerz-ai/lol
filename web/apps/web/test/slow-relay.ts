// A relay whose answers a test gives one by one, and the clock that says when it is asked again.
import type { Call } from '@web/protocol';
import type { ReposHost } from '../app/deck/git/repos';
import type { Deck } from '../app/deck/store/types';
import { settle } from './relay';

export const slowRelay = () => {
  const asked: { readonly name: Call; readonly input: unknown }[] = [];
  const waiting: { readonly ok: (out: unknown) => void; readonly no: (why: unknown) => void }[] =
    [];
  const timers = new Set<{ readonly run: () => void; readonly ms: number; due: number }>();
  let now = 0;
  const host: ReposHost = {
    now: () => now,
    every: (run, ms) => {
      const timer = { run, ms, due: now + ms };
      timers.add(timer);
      return () => void timers.delete(timer);
    },
  };
  const deck = {
    call: (_: string, name: Call, input: unknown) => {
      asked.push({ name, input });
      return new Promise((ok, no) => void waiting.push({ ok, no }));
    },
  } as unknown as Pick<Deck, 'call'>;
  return {
    deck,
    host,
    /** Every question, oldest first. */
    asked,
    /** Answers a question, the last one unless told which. */
    answer: async (out: unknown, at = waiting.length - 1): Promise<void> => {
      waiting[at]?.ok(out);
      await settle();
    },
    refuse: async (why: unknown, at = waiting.length - 1): Promise<void> => {
      waiting[at]?.no(why);
      await settle();
    },
    pass: async (ms: number): Promise<void> => {
      const end = now + ms;
      for (;;) {
        const next = [...timers].sort((a, b) => a.due - b.due)[0];
        if (next === undefined || next.due > end) break;
        now = next.due;
        next.due += next.ms;
        next.run();
      }
      now = end;
      await settle();
    },
    /** How many wait to ask again. */
    timers: (): number => timers.size,
  };
};
