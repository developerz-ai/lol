// A link in what a relay sent: it asks before it leads away. Held with Ctrl or another key, or
// pressed with the middle button, it is the browser's, as any link.

import type { JSX } from '@solidjs/web';
import { webPage } from '../parts/web-page';
import { type Nav, useNav } from './nav';

/** Asks before it leads away; answers whether it is a web page at all. */
export const askLink = (nav: Nav, address: string): boolean => {
  const href = webPage(address);
  if (href !== undefined) nav.open({ name: 'link', href });
  return href !== undefined;
};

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
        if (event.ctrlKey || event.metaKey || event.shiftKey) return;
        if (askLink(nav, props.href)) event.preventDefault();
      }}
    >
      {props.children}
    </a>
  );
}
