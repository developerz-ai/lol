// The copy button beside the one command of the front page: the only script there. The server draws
// the kit's `CopyButton`, and this makes it work. Drawn again in the browser it would bring all of
// Solid along, 24 kB for one press; so it does by hand what the kit's own handler does.
import { announce } from '@ultimat3/ui';
import { iconCheck } from '@ultimat3/ui/icons/check';
import { iconCopy } from '@ultimat3/ui/icons/copy';

export interface CopyProps {
  readonly value: string;
  readonly copied: string;
}

type Glyph = typeof iconCopy;

const SHOWN_MS = 1600;

const draw = (icon: SVGElement | null, glyph: Glyph): void => {
  while (icon?.firstChild) icon.removeChild(icon.firstChild);
  for (const [tag, attributes] of glyph) {
    const shape = document.createElementNS('http://www.w3.org/2000/svg', tag);
    for (const [name, value] of Object.entries(attributes)) shape.setAttribute(name, String(value));
    icon?.appendChild(shape);
  }
};

export function mount(el: HTMLElement, props: CopyProps): () => void {
  const button = el.querySelector('button');
  const icon = el.querySelector('svg');
  const label = button?.getAttribute('aria-label') ?? '';
  let later: ReturnType<typeof setTimeout> | undefined;
  const says = (copied: boolean): void => {
    button?.setAttribute('aria-label', copied ? props.copied : label);
    button?.setAttribute('data-copied', String(copied));
    draw(icon, copied ? iconCheck : iconCopy);
  };
  const press = async (): Promise<void> => {
    try {
      await navigator.clipboard.writeText(props.value);
    } catch {
      // Refused, or no clipboard at this address: the command can still be marked and copied.
      return;
    }
    says(true);
    announce(props.copied);
    clearTimeout(later);
    later = setTimeout(() => says(false), SHOWN_MS);
  };
  const onClick = (): void => void press();
  button?.addEventListener('click', onClick);
  return () => {
    clearTimeout(later);
    button?.removeEventListener('click', onClick);
  };
}
