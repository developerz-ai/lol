// A link in what a relay sent: it asks before it leads away. Held with Ctrl or another key, or
// pressed with the middle button, it is the browser's, as any link.

import type { JSX } from '@solidjs/web';
import { webPage } from '../parts/web-page';
import { useNav } from './nav';

export function AwayLink(props: {
  readonly href: string;
  readonly class?: string | undefined;
  readonly children: JSX.Element;
}): JSX.Element {
  const nav = useNav();
  return (
    <a
      href={webPage(props.href)}
      target="_blank"
      rel="noreferrer"
      class={props.class}
      onClick={(event) => {
        const href = webPage(props.href);
        if (href === undefined || event.ctrlKey || event.metaKey || event.shiftKey) return;
        event.preventDefault();
        nav.open({ name: 'link', href });
      }}
    >
      {props.children}
    </a>
  );
}
