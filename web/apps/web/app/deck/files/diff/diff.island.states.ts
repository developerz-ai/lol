// The view of the changes in its forms: `bunx x shot --island diff`.
import { defineIslandStates } from '@ultimat3/testing';
import type { DiffProps } from './diff.island';

const at = (id: string, title: string, width: number, props: Omit<DiffProps, 'label'>) => {
  const all: DiffProps = { label: 'Changes in basket.ts', ...props };
  return { id, title, props: { ...all }, viewport: { width, height: 844 } };
};

export const diffStates = defineIslandStates({
  island: 'apps/web/app/deck/files/diff/diff.island.tsx',
  states: [
    at('default', 'four changes in a file', 1100, { scene: 'basket' }),
    at('sides', 'the same, side by side', 1100, { scene: 'basket', isWide: true }),
    at('narrow', 'beside a tree, on a small desktop', 700, { scene: 'basket' }),
    at('phone', 'on a phone', 390, { scene: 'basket' }),
    at('new', 'a file that was not there', 1100, { scene: 'fresh' }),
    at('gone', 'a file that is gone', 700, { scene: 'gone' }),
    at('same', 'nothing is another', 700, { scene: 'same' }),
    at('rewritten', 'all of a large file is another', 1100, { scene: 'rewritten' }),
  ],
});
