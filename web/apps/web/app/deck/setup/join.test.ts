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
      const select = it.page().find('dialog select');
      if (select === null) expect.unreachable('nothing to pick a relay with');
      (select as { value: string }).value = 'new';
      it.page().fire(select, 'change');
      await it.settle();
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
