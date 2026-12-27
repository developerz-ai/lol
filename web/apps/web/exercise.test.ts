// The overrides load, and every primitive they turn off says why.
import { ctxOf, runWithContext } from '@ultimat3/core';
import { expect, unitTest } from '@ultimat3/testing';
import { api } from './api';
import { exercise } from './exercise';
import { useDatabase } from './test/database';
import { githubPerson, signedIn } from './test/people';

useDatabase();

unitTest('apps/web/exercise.ts loads, and every off entry names its reason', () => {
  for (const [name, entry] of exercise.entries) {
    if ('off' in entry) {
      expect({ name, blank: entry.off.trim() === '' }).toEqual({ name, blank: false });
    }
  }
  expect(exercise.entries).toBeInstanceOf(Map);
});

unitTest(
  'an input that has to name a row names one of whoever calls, as often as asked',
  async () => {
    const ada = await signedIn(githubPerson(4711, 'ada'));
    const inputOf = async (name: string, drawn: Record<string, unknown> = {}): Promise<unknown> => {
      const entry = exercise.entries.get(name);
      if (entry === undefined || !('input' in entry))
        return expect.unreachable(`no input: ${name}`);
      return runWithContext(ctxOf({ actor: ada }), async () => entry.input?.(drawn));
    };
    const { deckStart, pushOn, relayAdd, relayRename, relayToken } = api.actions;
    for (const _again of [1, 2]) {
      await deckStart.as(ada, (await inputOf('deckStart')) as never);
      await relayAdd.as(ada, (await inputOf('relayAdd')) as never);
      await relayRename.as(ada, (await inputOf('relayRename', { name: 'mine' })) as never);
      expect(await relayToken.as(ada, (await inputOf('relayToken')) as never)).toHaveProperty(
        'token',
      );
    }
    // Each call is another browser: one belongs to one person.
    const [one, other] = [await inputOf('pushOn'), await inputOf('pushOn')];
    expect(one).not.toEqual(other);
    expect(pushOn).toBeDefined();
  },
);
