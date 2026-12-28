// The viewers of the files window. The deck loads this script when somebody opens a file that is
// drawn (`load.ts`) and mounts it there; on the page it belongs to it has no file, and does nothing.
import { render } from '@solidjs/web';
import { mountOver } from '@ultimat3/render/client';
import { lookStrings } from '@web/i18n/look';
import { Kit, startKit } from '../../parts/kit';
import { Text } from '../../parts/text';
import type { LookProps } from './contract';
import { Look } from './look';
import { putOn } from './styles';

export function mount(el: HTMLElement, props: LookProps | Record<never, never>): () => void {
  if (!('path' in props)) return () => undefined;
  startKit();
  const takeOff = putOn(document);
  const undraw = mountOver(el, (root) =>
    render(
      () => (
        <Text strings={lookStrings}>
          <Kit>
            <Look {...props} />
          </Kit>
        </Text>
      ),
      root,
    ),
  );
  return () => {
    undraw();
    takeOff();
  };
}
