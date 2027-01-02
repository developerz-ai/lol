// What a join link opens, as a browser runs it.
import { expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';

const globals = { location: { hostname: 'lol.example.com' } };

describeStage(
  'join',
  (it) => {
    const main = () => it.text('main');
    const joined = () => it.asked('join');

    test('it says which relay and what it will hold, and hides the password', async () => {
      await it.until(() => main().includes('relay-2.example.com'));
      expect(main()).toContain('join only if you know who that is');
      // Out of the address as soon as it is read, and not asked for: the link had it.
      await it.arrives({ at: 'join', address: 'relay-2.example.com' });
      expect(it.button('Password of the relay')).toBeUndefined();
      expect(joined()).toEqual([]);
    });

    test('a second link in the same tab does not get the first one’s password', async () => {
      it.stage().nav.go({ at: 'join', address: 'other.example.net' });
      await it.until(() => main().includes('other.example.net'));
      const { refuse, refuseTo } = it.stage();
      refuseTo('join', refuse({ code: 'not_member', message: 'Enter its password.' }));
      await it.press('Join');
      expect(joined()).toEqual([{ address: 'other.example.net' }]);
      expect(main()).toContain('Enter its password.');
      it.stage().nav.go({ at: 'join', address: 'third.example.net', password: 'three' });
      await it.until(() => main().includes('third.example.net'));
      // Nor the refusal of the one before.
      expect(main()).not.toContain('Enter its password.');
    });

    test('an old password is asked for anew, and then it goes to the servers', async () => {
      const { refuse, refuseTo } = it.stage();
      refuseTo('join', refuse({ code: 'bad_password', message: 'This is not its password.' }));
      await it.press('Join');
      expect(joined().at(-1)).toEqual({ address: 'third.example.net', password: 'three' });
      refuseTo('join', undefined);
      await it.fill('Password of the relay', ' four ');
      await it.press('Join');
      expect(joined().at(-1)).toEqual({ address: 'third.example.net', password: 'four' });
      await it.arrives({ at: 'fleet' });
    });

    test('who has gone on by the time of the answer stays there, and is told', async () => {
      const { deck, nav } = it.stage();
      const { join } = deck;
      const { promise, resolve } = Promise.withResolvers<void>();
      Object.assign(deck, {
        join: async (input: Parameters<typeof join>[0]) => {
          await promise;
          return join(input);
        },
      });
      nav.go({ at: 'join', address: 'fourth.example.net', password: 'four' });
      await it.until(() => main().includes('fourth.example.net'));
      await it.press('Join');
      nav.go({ at: 'settings' });
      await it.arrives({ at: 'settings' });
      resolve();
      await it.until(() => it.text().includes('You are on fourth.example.net now.'));
      expect(nav.place()).toEqual({ at: 'settings' });
      Object.assign(deck, { join });
    });

    test('a relay one is on already is not joined twice', async () => {
      const before = joined().length;
      it.stage().nav.go({ at: 'join', address: 'https://relay.example.com', password: 'word' });
      await it.until(() => main().includes('You are on this relay already.'));
      await it.press('To your servers');
      await it.arrives({ at: 'fleet' });
      expect(joined()).toHaveLength(before);
    });
  },
  { globals },
);

describeStage(
  'add-box',
  (it) => {
    test('two relays: one is picked, the new server is on it and its page opens', async () => {
      await it.until(() => it.text('dialog').includes('Add a server'));
      expect(it.text('dialog')).not.toContain('Relay');
      await it.stage().deck.join({ address: 'relay-2.example.com' });
      await it.settle();
      await it.choose('Relay', 'relay-2');
      await it.fill('Servers', 'root@203.0.113.77');
      await it.fill('Password of the server', 'once');
      await it.press('Add server');
      const added = it
        .stage()
        .deck.boxIds()
        .find((id) => id.startsWith('new/'));
      if (added === undefined) expect.unreachable('no server on the new relay');
      await it.arrives({ at: 'box', box: added });
      expect(it.stage().nav.sheet()).toBeUndefined();
    });

    test('Enter pressed again while it works adds nothing twice, as with the button', async () => {
      const before = it.asked('box.add').length;
      const usual = it.stage().usual('box.add');
      const { promise, resolve } = Promise.withResolvers<void>();
      it.stage().answer('box.add', async (input, relay) => {
        await promise;
        return usual(input, relay);
      });
      it.stage().nav.open({ name: 'add-box' });
      await it.until(() => it.text('dialog').includes('Add a server'));
      await it.fill('Servers', 'root@203.0.113.78');
      await it.fill('Password of the server', 'once');
      for (const _ of [1, 2]) await it.key('dialog input[type="password"]', 'Enter');
      expect(it.asked('box.add')).toHaveLength(before + 1);
      resolve();
      await it.until(() => it.stage().nav.sheet() === undefined);
      it.stage().answer('box.add', usual);
    });

    test('who has gone on by the time of the answer stays there, and hears of it', async () => {
      const usual = it.stage().usual('box.add');
      const asks = async (host: string): Promise<void> => {
        it.stage().nav.open({ name: 'add-box' });
        await it.until(() => it.text('dialog').includes('Add a server'));
        await it.fill('Servers', `root@${host}`);
        await it.fill('Password of the server', 'once');
        await it.key('dialog input[type="password"]', 'Enter');
        it.stage().nav.go({ at: 'settings' });
        await it.arrives({ at: 'settings' });
      };
      const later = (answer: typeof usual) => {
        const { promise, resolve } = Promise.withResolvers<void>();
        it.stage().answer('box.add', async (input, relay) => {
          await promise;
          return answer(input, relay);
        });
        return resolve;
      };
      const comes = later(usual);
      await asks('203.0.113.79');
      comes();
      await it.until(() => it.text().includes('Added: 203.0.113.79'));
      expect(it.stage().nav.place()).toEqual({ at: 'settings' });

      const fails = later(() => {
        throw it.stage().refuse({ code: 'invalid', message: 'This name is taken.' });
      });
      await asks('203.0.113.80');
      fails();
      await it.until(() => it.text().includes('This name is taken.'));
      it.stage().answer('box.add', usual);
    });

    test('without a relay that answers it leads to the first steps', async () => {
      for (const { id } of it.stage().deck.relays()) it.stage().setRelay(id, { state: 'lost' });
      it.stage().nav.open({ name: 'add-box' });
      await it.until(() => it.text('dialog').includes('Add relay'));
      await it.press('Add relay');
      await it.arrives({ at: 'setup' });
    });
  },
  { globals },
);
