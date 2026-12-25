// The rest of what can be done with a thing, behind three dots: the kit's menu, loaded after the
// page. Until it is there the dots stand alone, and a press on them waits for it.

import type { JSX } from '@solidjs/web';
import type { IconGlyph } from '@ultimat3/ui';
import { iconEllipsis } from '@ultimat3/ui/icons/ellipsis';
import { createSignal, onCleanup, Show } from 'solid-js';
import { IconButton } from './button';
import { loadOver } from './later';
import { useToast } from './toast';

export interface MenuItem {
  readonly label: string;
  readonly onSelect: () => void;
  readonly danger?: boolean | undefined;
  readonly disabled?: boolean | undefined;
}

export interface MenuProps {
  readonly label: string;
  readonly items: readonly MenuItem[];
  readonly icon?: IconGlyph | undefined;
}

type Over = Awaited<ReturnType<typeof loadOver>>;
/** Once it is there, the menus of the next page have it from the start. */
let here: Over | undefined;

export function Menu(props: MenuProps): JSX.Element {
  const toast = useToast();
  const [over, setOver] = createSignal<{ readonly part: Over } | undefined>(
    here === undefined ? undefined : { part: here },
  );
  let pressed = false;
  let gone = false;
  onCleanup(() => {
    gone = true;
  });
  if (here === undefined) {
    loadOver().then(
      (part) => {
        here = part;
        if (!gone) setOver({ part });
      },
      // Said when somebody wants it.
      () => undefined,
    );
  }
  const icon = (): IconGlyph => props.icon ?? iconEllipsis;
  return (
    <Show
      when={over()}
      keyed
      fallback={
        <IconButton
          icon={icon()}
          label={props.label}
          onClick={() => {
            pressed = true;
            loadOver().then((part) => setOver({ part }), toast.fail);
          }}
        />
      }
    >
      {(it) => {
        const { MenuOver } = it.part;
        return <MenuOver label={props.label} items={props.items} icon={icon()} open={pressed} />;
      }}
    </Show>
  );
}
