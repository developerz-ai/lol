import { expect, test } from 'bun:test';
import { join } from 'node:path';
import { buildIslands } from '@ultimat3/cli';
import { mountIsland } from '@ultimat3/testing';
import { iconCheck } from '@ultimat3/ui/icons/check';
import { settle } from '../test/relay';
import { copyStates } from './copy.island.states';

const BUILD_MS = 240_000;
const [state] = copyStates.states;

const button = async (writeText: (text: string) => Promise<void>) => {
  const page = await mountIsland({
    build: buildIslands,
    root: join(import.meta.dir, '../../..'),
    file: copyStates.island,
    props: { ...state?.props },
    shell: '<button aria-label="Copy the command"><svg></svg></button>',
    globals: { navigator: { clipboard: { writeText } } },
  });
  // The micro-DOM finds nothing by id; the kit speaks through an element it looks up so.
  const region = { textContent: '' };
  Object.assign(document, { getElementById: () => region });
  return {
    said: () => region.textContent,
    drawn: () => page.all('svg path').map((path) => path.getAttribute('d')),
    label: () => page.find('button')?.getAttribute('aria-label'),
    press: async () => {
      page.fire('button', 'click');
      await settle();
    },
  };
};

test(
  'a refused clipboard is not called copied',
  async () => {
    const { label, press } = await button(() =>
      Promise.reject(new DOMException('no', 'NotAllowedError')),
    );
    await press();
    expect(label()).toBe('Copy the command');
  },
  BUILD_MS,
);

test(
  'one press copies the command and says so',
  async () => {
    const copied: string[] = [];
    const { drawn, label, press, said } = await button(async (text) => void copied.push(text));
    expect(label()).toBe('Copy the command');
    await press();
    expect(copied).toEqual(['curl -fsSL https://lol.developerz.ai/relay.sh | sh']);
    expect([label(), said()]).toEqual(['Copied', 'Copied']);
    expect(drawn()).toEqual([iconCheck[0]?.[1].d as string]);
  },
  BUILD_MS,
);
