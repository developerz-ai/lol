// The viewers of the files window. The deck loads this script when somebody opens a file that is
// drawn (`load.ts`) and mounts it there; on the page it belongs to it has no file, and does nothing.
import { type JSX, render } from '@solidjs/web';
import { mountOver } from '@ultimat3/render/client';
import { lookStrings } from '@web/i18n/look';
import { Kit, startKit } from '../../parts/kit';
import { Text } from '../../parts/text';
import type { LookProps, RestProps } from './contract';
import { Look } from './look';
import { putOn } from './styles';
import { Rest } from './take';

const draw = (el: HTMLElement, what: () => JSX.Element): (() => void) => {
  startKit();
  const takeOff = putOn(document);
  const undraw = mountOver(el, (root) =>
    render(
      () => (
        <Text strings={lookStrings}>
          <Kit>{what()}</Kit>
        </Text>
      ),
      root,
    ),
  );
  return () => {
    undraw();
    takeOff();
  };
};

export function mount(el: HTMLElement, props: LookProps | Record<never, never>): () => void {
  return 'path' in props ? draw(el, () => <Look {...props} />) : () => undefined;
}

/** For a text that the deck shows itself. */
export const rest = (el: HTMLElement, props: RestProps): (() => void) =>
  draw(el, () => <Rest {...props} />);
