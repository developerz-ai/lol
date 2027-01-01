// What comes from outside of the page, over the deck's own navigation.
import { expect, test } from 'bun:test';
import { aWindow } from '../../test/history';
import { createNav } from '../deck/nav/nav';
import { hearLaunches, hearWorker, type Launches, takeOffer } from './in-page';

const aNav = (hash = '') => {
  const { host } = aWindow(hash);
  const nav = createNav(host);
  return { host, nav, at: () => [host.location.hash, nav.sheet()?.name] };
};

test('opened by what the icon offers, the page has that over it, and an address of its own', () => {
  const asked = [
    ['#/new/task', 'start'],
    ['#/new/terminal', 'switch'],
  ] as const;
  for (const [hash, sheet] of asked) {
    const { host, nav, at } = aNav(hash);
    takeOffer(nav, hash);
    expect(at()).toEqual(['#/', sheet]);
    // Loaded anew it is as it was left: a sheet that was closed stays closed.
    nav.close();
    expect(createNav(host).sheet()).toBeUndefined();
  }
  const { nav, at } = aNav('#/box/r/b');
  takeOffer(nav, '#/box/r/b');
  expect(at()).toEqual(['#/box/r/b', undefined]);
});

/** Hands over at once what has come before anybody listened, as Chromium does. */
const aQueue = (...before: readonly string[]) => {
  let hear: Parameters<Launches['setConsumer']>[0] = () => undefined;
  const launches: Launches = {
    setConsumer: (consumer) => {
      hear = consumer;
      for (const targetURL of before) hear({ targetURL });
    },
  };
  return {
    launches,
    launch: (targetURL?: string) => hear(targetURL === undefined ? {} : { targetURL }),
  };
};

const DECK = 'https://lol.example.com/deck';

test('an app that is open goes where it is opened once more, and stays where it is by its icon', () => {
  const { nav, at } = aNav('#/box/r/b');
  const { launches, launch } = aQueue();
  hearLaunches(launches, nav);
  launch(DECK);
  launch();
  expect(at()).toEqual(['#/box/r/b', undefined]);
  launch(`${DECK}#/new/task`);
  expect(at()).toEqual(['#/box/r/b', 'start']);
  launch(`${DECK}#/`);
  expect(at()).toEqual(['#/', undefined]);
  launch(`${DECK}#/join/relay.example.com`);
  expect(at()).toEqual(['#/join/relay.example.com', undefined]);
});

test('how the page itself was opened is told once more after a reload, and is no wish', () => {
  const { nav, at } = aNav('#/settings');
  hearLaunches(aQueue(`${DECK}#/new/task`).launches, nav);
  expect(at()).toEqual(['#/settings', undefined]);
  // Most browsers have no such thing.
  expect(() => hearLaunches(undefined, nav)).not.toThrow();
});

test('once it is there the page says so: a worker that hears nothing leads it by its address', async () => {
  const { nav, at } = aNav();
  const worker = new EventTarget();
  const stop = hearWorker(worker as never, nav, () => undefined);
  const { port1, port2 } = new MessageChannel();
  const answered = new Promise((resolve) => {
    port1.onmessage = () => resolve(at());
  });
  const data = { go: '#/session/r/s' };
  worker.dispatchEvent(new MessageEvent('message', { data, ports: [port2] }));
  expect(await answered).toEqual(['#/session/r/s', undefined]);
  port1.close();
  stop();
});

test('the worker leads to a place and asks for the number, until nobody listens', () => {
  const { nav, at } = aNav();
  const worker = new EventTarget();
  let counted = 0;
  const say = (data: unknown) => worker.dispatchEvent(new MessageEvent('message', { data }));
  const stop = hearWorker(worker as never, nav, () => {
    counted += 1;
  });
  for (const data of [null, 'text', { type: 'AppUpdateAvailable' }, { go: '' }]) say(data);
  expect([at(), counted]).toEqual([['', undefined], 0]);
  say({ go: '#/session/r/s' });
  say({ count: true });
  expect([at(), counted]).toEqual([['#/session/r/s', undefined], 1]);
  stop();
  say({ go: '#/settings' });
  expect(at()).toEqual(['#/session/r/s', undefined]);
  expect(() => hearWorker(undefined, nav, () => undefined)()).not.toThrow();
});
