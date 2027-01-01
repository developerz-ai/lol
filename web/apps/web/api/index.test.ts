import { expect, unitTest } from '@ultimat3/testing';
import { api } from './index';

unitTest('these are the calls the deck has, and only one of them is for everybody', () => {
  const open = Object.entries(api.actions)
    .filter(([, target]) => target.describe().permissions.length === 0)
    .map(([name]) => name);
  expect(open).toEqual(['health']);
  expect(Object.keys(api.actions).sort()).toEqual([
    'accountDelete',
    'deckStart',
    'health',
    'pushOff',
    'pushOn',
    'relayAdd',
    'relayOrder',
    'relayRemove',
    'relayRename',
    'relayToken',
    'sessionsEnd',
  ]);
});
