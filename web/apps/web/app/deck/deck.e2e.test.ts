// The page, the hub and a relay together, in a real browser: one visit, from the join link on. The
// hub and the relay are updated apart, so a change of what they say to each other can pass the tests
// of both and break all of it.
//
// Real are the hub, the relay with its store on the disk, and on the server tmux, bash and every
// script the relay runs there. Made up are GitHub (`dev/github.ts`), the network (all servers are at
// 127.0.0.1, where the real relay never goes, and the way to the relay can be shut) and lol.
import { appendFile, mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import {
  afterAll,
  allowHost,
  e2eTest,
  expect,
  type PageLike,
  pressKey,
  realClock,
  setViewport,
} from '@ultimat3/testing';
import type { LinkEvent } from '@web/protocol';
import { ssh } from '../../../../packages/relay/src/box';
import { Host } from '../../../../packages/relay/src/box/host';
import { frontOf } from '../../../../packages/relay/src/box/testing/front';
import { furnish } from '../../../../packages/relay/src/box/testing/host';
import { startSshd } from '../../../../packages/relay/src/box/testing/sshd';
import { hubNotifier } from '../../../../packages/relay/src/notify';
import { type Relay, startRelay } from '../../../../packages/relay/src/server';
import { Store } from '../../../../packages/relay/src/store/store';
import { hubVerifier } from '../../../../packages/relay/src/token';
import { shaking } from '../../test/shake';

const HERE = '127.0.0.1';
const BOX = 'box-1.example.com';
const RELAY_PASSWORD = 'open sesame';
const BOX_PASSWORD = 'used only once';
/** The runner's: a test it ends says nothing of what it waited for. */
const LIMIT_MS = 300_000;
/** For all there is to wait for. The rest is for the last look at the page, and to clean up. */
const WHOLE_MS = 200_000;
/** For one thing to happen, however busy the machine is; then the test is red, and says for what. */
const PATIENCE_MS = 45_000;
/** To look for races: see there. */
const shake = shaking(Number(Bun.env.SHAKE ?? 0));

/** Closed here once more, the last one first: a test that ran out of time does not come to it. */
const left: AsyncDisposable[] = [];
afterAll(async () => {
  for (const one of left.splice(0).reverse()) await one[Symbol.asyncDispose]();
});
const held = <T extends AsyncDisposable>(one: T): T => {
  left.push(one);
  return one;
};

const folder = async () => {
  const path = await mkdtemp(join(tmpdir(), 'lol-relay-'));
  return { path, [Symbol.asyncDispose]: () => rm(path, { recursive: true, force: true }) };
};

/** The relay as its container puts it together (`main.ts`), which can be stopped and started anew. */
const relayIn = (data: string, hub: string, installer: string, logs: string[]) => {
  let running: Relay | undefined;
  const log = (line: string, thrown?: unknown): void => {
    logs.push(thrown === undefined ? line : `${line}: ${thrown}`);
  };
  const stop = async (): Promise<void> => {
    await running?.stop();
    running = undefined;
  };
  return {
    /** Another one after each start. */
    get port(): number {
      return running?.port ?? 0;
    },
    start(address: string): void {
      const store = Store.open(join(data, 'relay.db'), 'a secret that is long enough for this');
      running = startRelay({
        store,
        ssh: { ...ssh, host: (env, events) => new Host(env, events, { installer }) },
        verifier: hubVerifier({ hub, audience: address, now: Date.now }),
        notifier: hubNotifier({ hub, log }),
        dial: () => Promise.resolve(HERE),
        password: RELAY_PASSWORD,
        info: { id: store.id(), name: 'relay of tests', version: 'test' },
        hub,
        hostname: HERE,
        port: 0,
        proxies: 0,
        log,
      });
    },
    stop,
    [Symbol.asyncDispose]: stop,
  };
};

/** What a person does on the page, and what they see there. */
const handOn = (page: PageLike, logs: readonly string[]) => {
  /** What a test knows is in the script: the page takes a function as it is written. */
  const run = <T>(script: string) => page.evaluate(new Function(`return (${script})`) as () => T);
  const over = performance.now() + WHOLE_MS;
  /** What stood in the terminal when one looked last. */
  let printed = '';
  const wait = async (what: string, seen: () => Promise<boolean>): Promise<void> => {
    await shake.step();
    const end = Math.min(performance.now() + PATIENCE_MS, over);
    // A page that is being loaded has nothing to ask.
    while (!(await seen().catch(() => false))) {
      if (performance.now() > end) {
        const shown = await run<string>('document.body.innerText').catch(String);
        expect.unreachable(
          `never: ${what}\nthe page:\n${shown}\nthe terminal, as last read:\n${printed}\nthe relay:\n${logs.join('\n')}`,
        );
      }
      await Bun.sleep(50);
    }
  };
  const until = (what: string) => wait(what, () => run<boolean>(`Boolean(${what})`));
  /** Does something with an element as soon as it is there and can be used: nothing under a dialog has the focus. */
  const use = (does: 'click' | 'focus', name: string, found: string) =>
    wait(`${does} "${name}"`, () =>
      run<boolean>(`((one) => {
        if (!one?.checkVisibility() || one.disabled || one.ariaDisabled === 'true') return false;
        one.${does}();
        return '${does}' === 'click' || document.activeElement === one;
      })(${found})`),
    );
  const type = async (text: string): Promise<void> => {
    for (const key of text) await pressKey(page, key);
  };
  const shows = (words: string): string =>
    `document.body.innerText.includes(${JSON.stringify(words)})`;
  /** With `mouse` on the terminal in view, in pixels from its top left corner. */
  const onScreen = <T>(does: string) =>
    run<T>(`(() => {
      const screen = document.querySelector('[data-state="live"] .xterm-screen');
      const { left, top, width, height } = screen.getBoundingClientRect();
      const mouse = (kind, across, down) =>
        screen.dispatchEvent(new MouseEvent(kind, { bubbles: true, cancelable: true, view: window,
          detail: 1, clientX: left + across, clientY: top + down }));
      ${does}
    })()`);
  return {
    run: async <T>(script: string): Promise<T> => {
      await shake.step();
      return await run<T>(script);
    },
    wait,
    until,
    type,
    says: (words: string) => until(shows(words)),
    saysNoMore: (words: string) => until(`!${shows(words)}`),
    click: (selector: string) => use('click', selector, `document.querySelector('${selector}')`),
    /** The button that says this, or is called so. */
    press: (name: string) =>
      use(
        'click',
        name,
        `[...document.querySelectorAll('button')]
          .find((one) => (one.ariaLabel ?? one.innerText.trim()) === '${name}')`,
      ),
    /** Types into the field with this name. */
    fill: async (name: string, text: string): Promise<void> => {
      const field = `[...document.querySelectorAll('input, textarea')]
        .find((one) => (one.ariaLabel ?? one.labels[0]?.textContent.trim()) === '${name}')`;
      await use('focus', name, field);
      await type(text);
      await until(`${field}?.value === ${JSON.stringify(text)}`);
    },
    /** A line for the shell, once the page has given the terminal the keys: a person does nothing for it. */
    enter: async (line: string): Promise<void> => {
      const keys = `document.querySelector('[data-state="live"] .xterm-helper-textarea')`;
      await until(`${keys} !== null && document.activeElement === ${keys}`);
      await type(line);
      await pressKey(page, 'Enter');
    },
    /** What one gets who marks the terminal and copies: a graphics card draws it, there is no text. */
    prints: (...words: readonly string[]) =>
      wait(`in the terminal: ${words.join(', ')}`, async () => {
        printed = await onScreen<string>(`
          mouse('mousedown', 1, 1);
          mouse('mousemove', width - 1, height - 1);
          mouse('mouseup', width - 1, height - 1);
          const clipboardData = new DataTransfer();
          screen.dispatchEvent(new ClipboardEvent('copy', { clipboardData, bubbles: true }));
          return clipboardData.getData('text/plain');`);
        return words.every((each) => printed.includes(each));
      }),
    /** Presses what the first line of the terminal begins with. */
    pressFirst: () => onScreen(`mouse('mousedown', 20, 6); mouse('mouseup', 20, 6);`),
    /** Presses the file of this name in the tree. */
    pick: (name: string) =>
      use(
        'click',
        name,
        `[...document.querySelectorAll('dialog [role="treeitem"]')]
          .find((one) => one.children[1]?.textContent === '${name}')`,
      ),
    /** In the file that is open over the page. */
    reads: (words: string) =>
      until(`document.querySelector('dialog pre')?.textContent.includes(${JSON.stringify(words)})`),
  };
};

e2eTest(
  'one visit: a relay, a server, a terminal, its files and a task, over a lost relay and a new one',
  async ({ page }) => {
    // The relay runs in here, and goes by the time.
    using _ = realClock();
    const logs: string[] = [];
    const it = handOn(page, logs);
    await shake.pages();
    await page.goto('/auth/sso/github');
    await it.until(`location.pathname === '/deck'`);
    const hub = new URL(page.url()).origin;

    await using data = held(await folder());
    await using box = held(
      await startSshd({
        methods: ['publickey', 'password'],
        password: BOX_PASSWORD,
        readsKeys: true,
      }),
    );
    await furnish(box);
    await box.write('workspace/shop/src/cart.ts', 'const a = 1;\n\nexport const total = 3;\n');
    await box.write('workspace/shop/src/receipt.ts', 'export const receipt = 4;\n');
    await using relay = held(relayIn(data.path, hub, `file://${box.home}/install.sh`, logs));
    await using way = held(await frontOf(relay));
    const at = `${HERE}:${way.sshd.port}`;
    // The relay asks the hub for its keys.
    allowHost(new URL(hub).host);
    relay.start(`http://${at}`);

    // The link the relay prints, then a server it does not know yet.
    const link = `${encodeURIComponent(`http://${at}`)}~${encodeURIComponent(RELAY_PASSWORD)}`;
    await it.run(`location.hash = '#/join/${link}'`);
    // The page before it has a "Join" as well, for a moment longer.
    await it.says(at);
    await it.press('Join');
    await it.fill('Servers', `dev@${BOX}:${box.port}`);
    await it.fill('Password of the server', BOX_PASSWORD);
    await it.press('Add server');
    // Nothing goes there before somebody has said yes to the key it shows; then the password does.
    await it.says(`ED25519 key fingerprint is ${box.fingerprint}`);
    expect(box.logins).toEqual([]);
    await it.press('Yes, connect');

    // This button is there once the server is online and set up.
    await it.press(`New terminal on ${BOX}`);
    await it.enter('echo hello $((6 * 7))');
    await it.prints('hello 42');
    const terminal = await it.run<string>('location.hash');

    // A phone on its side: the terminal stands on the keyboard, whatever little can be seen over it.
    const [width, height] = await it.run<[number, number]>('[innerWidth, innerHeight]');
    const ends = (bottom: number): string =>
      `document.querySelector('[data-state="live"]').getBoundingClientRect().bottom === ${bottom}`;
    const tabs = `document.querySelector('main [role="tablist"]').checkVisibility()`;
    const covers = (left: string): Promise<boolean> =>
      it.run(`${left} && visualViewport.dispatchEvent(new Event('resize'))`);
    await setViewport(page, { width: 830, height: 412 });
    await it.until(`${ends(412)} && ${tabs}`);
    await covers(
      `Object.defineProperty(visualViewport, 'height', { configurable: true, value: 192 })`,
    );
    await it.until(ends(192));
    await covers('delete visualViewport.height');
    await it.until(`${ends(412)} && ${tabs}`);
    await setViewport(page, { width, height });

    // A path that was printed opens its file, with the tree beside it.
    await it.enter('clear; grep -Hn total workspace/shop/src/cart.ts');
    await it.prints('cart.ts:3:export');
    await it.pressFirst();
    await it.reads('total = 3');
    await it.pick('receipt.ts');
    await it.reads('receipt = 4');
    await pressKey(page, 'Escape');

    // The network goes and comes back: nobody has to do anything, and nothing is lost.
    const lost = `${at} does not answer.`;
    way.shut(true);
    await it.says(lost);
    way.shut(false);
    await it.saysNoMore(lost);
    await it.enter('echo back $((6 * 7))');
    await it.prints('cart.ts:3:export', 'back 42');

    await it.press(`New task on ${BOX}`);
    await it.fill('What should be done?', 'add the total');
    await it.press('Start');
    await it.until(`location.hash.startsWith('#/session/') && location.hash !== '${terminal}'`);
    const session = (await it.run<string>('location.hash')).split('.').at(-1);
    const events = `.lol/web/${session}/events.jsonl`;
    const lolWrites = (event: LinkEvent): Promise<void> =>
      appendFile(join(box.home, events), `${JSON.stringify(event)}\n`);
    const lolHas = (file: string, end: string) =>
      it.wait(`${end} in ${file}`, async () => (await box.read(file))?.endsWith(end) === true);
    await lolHas(events, '"working"}\n');
    await lolWrites({ at: Date.now(), t: 'text', agent: 'main', delta: 'The total is there. ' });
    await it.says('The total is there.');
    await it.says('lol reads it at its next step.');

    // The relay is updated in the middle of it: another one, with the data of the first.
    await relay.stop();
    way.shut(true);
    await it.says(lost);
    await lolWrites({ at: Date.now(), t: 'text', agent: 'main', delta: 'Its test is green.' });
    relay.start(`http://${at}`);
    way.shut(false);
    await it.saysNoMore(lost);
    await it.says('The total is there. Its test is green.');

    await it.fill('Message to lol', 'finish');
    await pressKey(page, 'Enter');
    await lolHas('lol-heard', '"finish"}\n');
    await lolWrites({ at: Date.now(), t: 'done', state: 'done', report: 'Two files changed.' });
    await it.says('Two files changed.');
    await it.says('lol works until it is done and checked.');

    // What is open when the page is loaded again is open again.
    await it.click(`a[data-row][href="${terminal}"]`);
    await it.prints('cart.ts:3:export', 'back 42');
    await it.press('Files');
    await it.pick('install.sh');
    await it.reads('echo installed');
    await it.run('Object.assign(window, { isOld: true }) && location.reload()');
    await it.until('window.isOld === undefined');
    await it.reads('echo installed');
    // On at once, with the keys alone: the first letter is the shell's too.
    await pressKey(page, 'Escape');
    await it.type('echo there $((6 * 7))');
    await pressKey(page, 'Enter');
    await it.prints('cart.ts:3:export', 'back 42', 'there 42');

    // The sections of the settings are one page: a step back leaves them all.
    const goes = async (href: string): Promise<void> => {
      await it.click(`a[href="${href}"]`);
      await it.until(`location.hash === '${href}'`);
    };
    for (const section of ['', '/account', '/key', '/relays']) await goes(`#/settings${section}`);
    await it.run('history.back()');
    await it.until(`location.hash === '#/settings'`);

    // Who leaves while a server is away hears where the relay's key is left.
    await box.listen(false);
    await it.wait('the relay has lost the server', async () =>
      logs.some((line) => line.includes(`${BOX} is offline`)),
    );
    await it.press(`More for ${at}`);
    await it.press('Leave relay');
    await it.says(`Leave ${at}?`);
    await it.press('Leave relay');
    await it.says('The relay could not clean up everywhere.');
    await it.says(`dev@${BOX}:${box.port}`);
    const [type, key] = (await box.read('.ssh/authorized_keys'))?.split(' ') ?? [];
    await it.says(`${type} ${key}`);
  },
  { timeoutMs: LIMIT_MS },
);
