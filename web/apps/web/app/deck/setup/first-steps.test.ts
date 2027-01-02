// From signed in to a server that is ready, as a browser runs it: the real page over a made-up
// deck, and what each step says when it is refused.
import { expect, test } from '@ultimat3/testing';
import type { Provider } from '@web/protocol';
import { describeStage } from '../../../test/stage';

const REFUSED = { code: 'key_refused', message: 'The server does not take your key.' } as const;

const router = (key: string): Provider => ({
  name: 'router',
  url: 'https://router.example.com/v1',
  key,
  sort: null,
  models: 6,
  addedAt: 1,
});

const globals = { location: { hostname: 'lol.example.com' } };

describeStage(
  'steps',
  (it) => {
    test('a relay that wants its password is named already', async () => {
      await it.until(() => it.text('main').includes('relay.example.com'));
      it.stage().setRelay('home', {
        state: 'refused',
        why: { code: 'not_member', message: 'Enter its password.' },
      });
      await it.settle();
      await it.fill('Password of the relay', 'word');
      await it.press('Join');
      expect(it.asked('join')).toEqual([{ address: 'relay.example.com', password: 'word' }]);
    });
  },
  { globals },
);

describeStage(
  'steps-empty',
  (it) => {
    test('a site that does not answer is no empty list: it says so, and is asked again', async () => {
      // Before the first drawing is looked at: nobody is sent to the first steps, and stays there.
      it.stage().hubSays({ code: 'no_hub', message: 'This site does not answer.' });
      await it.until(() => it.text('main').includes('This site does not answer.'));
      expect(it.text('main')).not.toContain('Set up lol');
      expect(it.text('main')).toContain('Your servers and tasks go on');
      await it.press('Try again');
      expect(it.asked('hub')).toHaveLength(1);
      it.stage().hubSays(undefined);
      await it.until(() => it.text('main').includes('Set up lol'));
    });

    const main = () => it.text('main');
    const relay = () => it.stage().deck.relays()[0];
    const boxes = () => it.stage().deck.boxIds();
    const wrong = () =>
      it
        .page()
        .all('main [role="alert"]')
        .map((each) => each.textContent.trim());

    test('somebody new starts here, and only the first step has something to do', async () => {
      await it.until(() => main().includes('Set up lol'));
      // Adding the first server would else turn the page into the list, under one's hands.
      expect(it.stage().nav.place()).toEqual({ at: 'setup' });
      expect(main()).toContain('curl -fsSL https://lol.developerz.ai/relay.sh | sh');
      expect(main().split('After step 1.')).toHaveLength(3);
    });

    test('1: a link that is none, an address without its password, a wrong password', async () => {
      await it.press('Join');
      expect(wrong()[0]).toContain('This is no link of a relay.');
      await it.fill('Link of the relay', 'relay-2.example.com');
      expect(wrong()).toEqual([]);
      const { refuse, refuseTo } = it.stage();
      refuseTo('join', refuse({ code: 'bad_password', message: 'This is not its password.' }));
      await it.fill('Password of the relay', 'wrong');
      await it.press('Join');
      expect(wrong()[0]).toContain('This is not its password.');
      expect(it.asked('join')).toEqual([{ address: 'relay-2.example.com', password: 'wrong' }]);
    });

    test('1: an old link asks for the password of now, and what is typed wins', async () => {
      await it.fill(
        'Link of the relay',
        'https://lol.developerz.ai/deck#/join/relay-2.example.com~old-word',
      );
      expect(it.button('Password of the relay')).toBeUndefined();
      await it.press('Join');
      // Not what was typed before the link was pasted.
      expect(it.asked('join').at(-1)).toMatchObject({ password: 'old-word' });
      await it.fill('Password of the relay', 'new-word');
      it.stage().refuseTo('join', undefined);
      await it.press('Join');
      expect(it.asked('join').at(-1)).toMatchObject({ password: 'new-word' });
      expect(main()).toContain('Relayrelay-2.example.com');
      expect(main()).not.toContain('After step 1.');
    });

    test('2: a key is missing, refused, and right', async () => {
      await it.press('Check and save');
      expect(wrong()).toEqual(['Paste the key.']);
      it.stage().answer('provider.set', () => {
        throw it.stage().refuse({ code: 'provider_failed', message: 'openrouter.ai says no.' });
      });
      await it.fill('API key', ' sk-or-1\n');
      await it.press('Fastest');
      expect(main()).toContain('The one that writes the most tokens a second.');
      await it.press('Check and save');
      expect(wrong()[0]).toContain('openrouter.ai says no.');
      expect(it.asked('provider.set')).toEqual([
        {
          name: 'openrouter',
          url: 'https://openrouter.ai/api/v1',
          key: 'sk-or-1',
          sort: 'throughput',
        },
      ]);
    });

    test('2: a form in the middle stays when the connection has a gap', async () => {
      const id = relay()?.id ?? '';
      it.stage().setRelay(id, { state: 'lost' });
      await it.settle();
      expect(main()).toContain('relay-2.example.com, no connection');
      expect(main()).toContain('API key');
      it.stage().setRelay(id, { state: 'online' });
      await it.settle();
    });

    test('2: another address is made whole, or named as none', async () => {
      await it.press('Another address');
      await it.press('Check and save');
      expect(wrong()[0]).toContain('This is not an address.');
      await it.fill('Address', 'localhost:11434/v1');
      await it.press('Check and save');
      expect(it.asked('provider.set').at(-1)).toEqual({
        name: 'local',
        url: 'http://localhost:11434/v1',
      });
    });

    test('2: a router that names no web page is not followed', async () => {
      await it.press('A router');
      it.stage().answer('provider.connect', () => ({
        url: 'javascript:alert(1)',
        code: 'LOLX-1',
        expiresAt: 0,
      }));
      await it.fill('Address', 'router.example.com');
      await it.press('Sign in');
      expect(wrong()[0]).toContain('The router names no page to approve on.');
      expect(main()).not.toContain('LOLX-1');
    });

    test('2: a router whose code is no code is not shown', async () => {
      it.stage().answer('provider.connect', () => ({
        url: 'https://router.example.com/device',
        code: '$(reboot)',
        expiresAt: 0,
      }));
      await it.press('Sign in');
      expect(wrong()[0]).toContain('The router sent something that is no code.');
      expect(main()).not.toContain('reboot');
    });

    test('2: a router says no there, and yes the next time, without a press here', async () => {
      const id = relay()?.id ?? '';
      it.stage().answer('provider.connect', ({ url }) => ({
        url: `https://${url}/device`,
        code: 'LOLX-4242',
        expiresAt: 0,
      }));
      await it.press('Sign in');
      expect(main()).toContain('LOLX-4242');
      expect(it.button('Open router.example.com')?.getAttribute('href')).toBe(
        'https://router.example.com/device',
      );
      await it.press('Cancel');
      await it.press('Sign in');
      it.stage().setRelay(id, {
        providerFailed: {
          url: 'router.example.com',
          why: { code: 'sign_in_denied', message: 'Somebody said no on the page.' },
        },
      });
      await it.settle();
      expect(wrong()[0]).toContain('Somebody said no on the page.');
      await it.press('Sign in');
      expect(wrong()).toEqual([]);
      it.stage().setRelay(id, { providers: [router('4f2a')] });
      await it.settle();
      expect(main()).toContain('router, 6 models');
      expect(main()).not.toContain('LOLX-4242');
    });

    test('2: one more provider is a press away', async () => {
      await it.press('Add another');
      await it.press('DeepSeek');
      it.stage().answer('provider.set', ({ name, url }) => ({ ...router('beef'), name, url }));
      await it.fill('API key', 'sk-1');
      await it.press('Check and save');
      expect(it.asked('provider.set').at(-1)).toMatchObject({ name: 'deepseek', key: 'sk-1' });
      // No sort where one host serves the model.
      expect(it.asked('provider.set').at(-1)).not.toHaveProperty('sort');
      expect(it.button('Add another')).toBeDefined();
    });

    test('3: what is missing is said when one adds, not while one types', async () => {
      expect(wrong()).toEqual([]);
      await it.press('Add server');
      expect(wrong()).toEqual([
        'Type an address, such as root@203.0.113.7.',
        'Type the password, or choose another way to sign in.',
      ]);
      await it.fill('Servers', 'root@203.0.113.7\nnot an address at all');
      expect(wrong()).toEqual([]);
      await it.press('Add server');
      expect(wrong()[0]).toContain('This is no address: not an address at all');
      expect(it.asked('box.add')).toEqual([]);
    });

    test('3: the ways in: the one line for the key, a key of one’s own', async () => {
      await it.fill('Servers', 'root@203.0.113.7\nubuntu@box-1.example.com:2222 shop');
      await it.press('I add its key');
      expect(main()).toContain('ssh root@203.0.113.7 "');
      expect(main()).toContain('ssh -p 2222 ubuntu@box-1.example.com "');
      await it.press('My own key');
      await it.fill('Private key', 'ssh-ed25519 AAAA');
      await it.press('Add 2 servers');
      expect(wrong()[0]).toContain('This is no private key.');
      expect(it.asked('key.set')).toEqual([]);
    });

    test('3: one is added, the other says why not; a second time only that one is asked', async () => {
      await it.press('Password');
      await it.fill('Password of the server', 'once');
      const add = it.stage();
      let refuse = true;
      const usual = add.usual('box.add');
      add.answer('box.add', (input, at) => {
        if (refuse && input.host !== '203.0.113.7') {
          throw add.refuse({ code: 'invalid', message: 'This name is taken.' });
        }
        return usual(input, at);
      });
      await it.press('Add 2 servers');
      expect(it.asked('box.add')).toHaveLength(2);
      expect(it.asked('box.add')[0]).toMatchObject({ host: '203.0.113.7', password: 'once' });
      expect(boxes()).toHaveLength(1);
      refuse = false;
      await it.press('Add another server');
      await it.fill('Servers', 'root@203.0.113.7');
      expect(wrong()[0]).toContain('On your list already: root@203.0.113.7');
      await it.fill('Servers', 'root@203.0.113.7\nubuntu@box-1.example.com:2222 shop');
      await it.press('I add its key');
      await it.press('Add server');
      expect(boxes()).toHaveLength(2);
      expect(it.asked('box.add').at(-1)).toEqual({
        host: 'box-1.example.com',
        port: 2222,
        user: 'ubuntu',
        name: 'shop',
      });
    });

    test('3: a server that refuses the key is let in with its password, or the one line', async () => {
      const [, shop = ''] = boxes();
      it.stage().setBox(shop, { state: 'refused', why: REFUSED });
      await it.settle();
      expect(main()).toContain('The server does not take your key.');
      expect(main()).toContain('ssh -p 2222 ubuntu@box-1.example.com "');
      await it.press('Try again');
      expect(it.asked('box.reconnect')).toEqual([{ box: shop }]);
      it.stage().answer('box.reconnect', () => {
        throw it.stage().refuse({ code: 'key_refused', message: 'It does not take the password.' });
      });
      await it.fill('Password of ubuntu@box-1.example.com:2222', 'once');
      await it.press('Sign in with password');
      expect(it.asked('box.reconnect').at(-1)).toEqual({ box: shop, password: 'once' });
      expect(main()).toContain('It does not take the password.');
    });

    test('3: a new server shows its key as ssh does, and one press goes on', async () => {
      const [, shop = ''] = boxes();
      const first = {
        code: 'host_key_changed',
        message: 'Nobody has said yet that this is the right server.',
        seen: 'SHA256:abc',
        keyType: 'ECDSA',
        isFirst: true,
      } as const;
      it.stage().setBox(shop, { state: 'refused', why: first });
      await it.settle();
      expect(main()).toContain('Is this your server?');
      expect(main()).toContain('ECDSA key fingerprint is SHA256:abc');
      expect(main()).toContain('ssh-keygen -lf /etc/ssh/ssh_host_ecdsa_key.pub');
      expect(main()).not.toContain('reinstall');
      expect(it.button('Sign in with password')).toBeUndefined();
      it.stage().answer('box.reconnect', () => {
        throw it.stage().refuse({ code: 'offline', message: 'The relay is away.' });
      });
      await it.press('Yes, connect');
      expect(it.asked('box.reconnect').at(-1)).toEqual({ box: shop, accept: 'SHA256:abc' });
      expect(main()).toContain('The relay is away.');
    });

    test('3: a server with another identity gets no password before its owner knows it', async () => {
      const [, shop = ''] = boxes();
      const changed = {
        code: 'host_key_changed',
        message: 'It shows another key.',
        seen: 'SHA256:abc',
      } as const;
      it.stage().setBox(shop, { why: changed });
      await it.settle();
      expect(main()).toContain('Did you reinstall it?');
      expect(main()).toContain('SHA256:abc');
      // An older relay does not say of which key that is: its owner looks it up among all of them.
      expect(main()).toContain('cat /etc/ssh/ssh_host_*_key.pub | ssh-keygen -lf -');
      expect(main()).not.toContain('ed25519');
      expect(it.button('Sign in with password')).toBeUndefined();
      it.stage().answer('box.reconnect', () => null);
      const before = it.asked('box.reconnect').length;
      await it.press('Yes, it is mine');
      expect(it.asked('box.reconnect')).toHaveLength(before);
      await it.press('Trust it');
      expect(it.asked('box.reconnect').at(-1)).toEqual({ box: shop, accept: 'SHA256:abc' });
      await it.press('No');
      expect(main()).toContain('It shows another key.');
      expect(main()).not.toContain('Did you reinstall it?');
      // Two buttons side by side: the wrong one is soon pressed.
      await it.press('Show the question again');
      expect(main()).toContain('Did you reinstall it?');
      await it.press('No');
      await it.press('Take it off the list');
      expect(boxes()).toHaveLength(1);
    });

    test('3: one that is off can be tried again, one with a failed step set up again', async () => {
      const [first = ''] = boxes();
      const box = it.stage().deck.box(first);
      if (box === undefined) expect.unreachable('it was added');
      it.stage().setBox(first, {
        state: 'offline',
        why: { code: 'offline', message: 'It is off.' },
      });
      await it.settle();
      expect(main()).toContain('It is off.');
      await it.press('Try again');
      expect(it.asked('box.reconnect').at(-1)).toEqual({ box: first });
      const setup = box.setup.map((step) =>
        step.id === 'lol'
          ? ({ ...step, state: 'failed', detail: 'No room.' } as const)
          : ({ ...step, state: 'done' } as const),
      );
      it.stage().setBox(first, { state: 'online', why: undefined, setup });
      await it.settle();
      expect(main()).toContain('No room.');
      await it.press('Try again');
      expect(it.asked('box.setup')).toEqual([{ box: first }]);
      expect(main()).not.toContain('That is all.');
    });

    test('a server is ready: one press to the first task on it', async () => {
      const [first = ''] = boxes();
      const box = it.stage().deck.box(first);
      if (box === undefined) expect.unreachable('it was added');
      const setup = box.setup.map((step) => ({ id: step.id, state: 'done' }) as const);
      it.stage().setBox(first, { state: 'online', setup });
      await it.settle();
      expect(main()).toContain('Ready');
      expect(main()).toContain('That is all.');
      await it.press('Start a task');
      await it.until(() => it.stage().nav.sheet() !== undefined);
      expect(it.stage().nav.sheet()).toEqual({ name: 'start', box: first });
    });
  },
  { globals },
);
