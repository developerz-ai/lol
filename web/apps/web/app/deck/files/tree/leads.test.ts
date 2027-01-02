import { expect, test } from 'bun:test';
import type { Place } from '../../nav/place';
import { createLeads, type LeadsOf } from './leads';

test('a terminal that comes late does not call back who went on', async () => {
  let place: Place = { at: 'session', session: 'home/1' };
  const went: Place[] = [];
  let come = (): void => undefined;
  const shell = { id: 'home/7', kind: 'shell', beside: 'home/1' };
  const { terminal } = createLeads({
    deck: {
      session: () => undefined,
      call: () =>
        new Promise((done) => {
          come = () => done(shell as never);
        }),
    } as LeadsOf['deck'],
    nav: {
      place: () => place,
      sheet: () => undefined,
      open: () => undefined,
      go: (next) => void went.push(next),
    },
    box: 'home/box-1',
    of: 'home/1',
  });
  const stayed = terminal('/home/me');
  come();
  await stayed;
  expect(went).toEqual([{ at: 'session', session: 'home/1', tab: 'home/7' }]);
  const left = terminal('/home/me');
  place = { at: 'fleet' };
  come();
  await left;
  expect(went).toHaveLength(1);
});
