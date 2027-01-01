// Every screen of the deck that is worth a picture: `bunx x shot --island stage`.
import { defineIslandStates } from '@ultimat3/testing';
import type { StageProps } from './stage.island';

const PHONE = { width: 390, height: 844 };
const DESK = { width: 1440, height: 900 };

const at = (id: string, title: string, props: StageProps) => {
  const plain = { ...props };
  return [
    { id, title, props: plain, viewport: DESK },
    { id: `${id}-phone`, title: `${title}, on a phone`, props: plain, viewport: PHONE },
  ];
};

export const stageStates = defineIslandStates({
  island: 'apps/web/app/deck/stage.island.tsx',
  states: [
    ...at('fleet', 'every server with its tasks', { at: '#/' }),
    ...at('box', 'one server, its disk almost full', { at: '#/box/home/box-2' }),
    ...at('box-offline', 'a server that does not answer', { at: '#/box/home/box-4' }),
    ...at('switch', 'anywhere in a few letters', { at: '#/', sheet: 'switch' }),
    {
      id: 'side-phone',
      title: 'from one task to any other, on a phone',
      props: { at: '#/session/home/1', sheet: 'side' },
      viewport: PHONE,
    },
    ...at('keys', 'the keys', { at: '#/', sheet: 'keys' }),
    ...at('task-works', 'a task in the middle of its work', { at: '#/session/home/1' }),
    ...at('task-asks', 'lol asks two things', { at: '#/session/home/2' }),
    ...at('task-done', 'a run is over: the report', { at: '#/session/home/3' }),
    ...at('task-blocked', 'only a person can go on', { at: '#/session/home/4' }),
    ...at('task-queued', 'it waits for a place', { at: '#/session/home/5' }),
    ...at('task-ended', 'its lol is gone', { at: '#/session/home/7' }),
    ...at('task-long', 'a run of days', { at: '#/session/home/8' }),
    ...at('start', 'a new task, from the first page', { at: '#/', sheet: 'start' }),
    ...at('steps-empty', 'the first steps, just signed in', { at: '#/', scene: 'empty' }),
    ...at('steps', 'the first steps, a relay is joined', { at: '#/setup', scene: 'bare' }),
    ...at('join', 'a join link was opened', { at: '#/join/relay-2.example.com~word' }),
    ...at('settings', 'the settings, or the list of them', { at: '#/settings' }),
    ...at('settings-providers', 'providers and model', { at: '#/settings/providers' }),
    ...at('settings-key', 'the key of the relay', { at: '#/settings/key' }),
    ...at('settings-device', 'notifications, and lol as an app', { at: '#/settings/look' }),
    ...at('settings-account', 'who one is here', { at: '#/settings/account' }),
    ...at('add-box', 'one more server', { at: '#/', sheet: 'add-box' }),
    ...at('terminal', 'the terminal of a task', { at: '#/session/home/1/term' }),
    ...at('shells', 'the terminals of a server', { at: '#/session/home/9' }),
    ...at('task-gone', 'a link to a task that was closed', { at: '#/session/home/99' }),
  ],
});
