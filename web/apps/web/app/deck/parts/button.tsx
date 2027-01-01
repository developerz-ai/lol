// What can be pressed. `primary` once on a screen, `plain` for the rest, `quiet` inside a list.
// The kit's button, link and icon button, in the deck's sizes: see `button.module.scss`.

import type { JSX } from '@solidjs/web';
import {
  Icon,
  type IconGlyph,
  Button as KitButton,
  IconButton as KitIcon,
  Link,
} from '@ultimat3/ui';
import { Show } from 'solid-js';
import styles from './button.module.scss';
import { type KeyOf, withKey } from './keys-of';
import { webPage } from './web-page';

export type ButtonKind = 'primary' | 'plain' | 'quiet' | 'danger';

interface Shared {
  readonly kind?: ButtonKind | undefined;
  readonly icon?: IconGlyph | undefined;
  readonly small?: boolean | undefined;
  /** As wide as what holds it: the one action of a phone's sheet. */
  readonly wide?: boolean | undefined;
  /** What it does, where its words do not say it all. */
  readonly title?: string | undefined;
  readonly children: JSX.Element;
}

export interface ButtonProps extends Shared {
  /** The key that does the same: it ends the tooltip. */
  readonly keys?: KeyOf | undefined;
  readonly onClick?: ((event: MouseEvent) => void) | undefined;
  readonly type?: 'button' | 'submit' | undefined;
  readonly disabled?: boolean | undefined;
  /** Its work runs: it keeps its place and its focus, and is not pressed twice. */
  readonly busy?: boolean | undefined;
}

export interface LinkButtonProps extends Shared {
  readonly href: string;
  /** Another site, in a tab of its own. Anything but a web page is no link. */
  readonly away?: boolean | undefined;
  /** Beside going there. */
  readonly onClick?: (() => void) | undefined;
}

const LOOKS = {
  primary: { variant: 'primary', tone: 'accent' },
  plain: { variant: 'secondary', tone: 'neutral' },
  quiet: { variant: 'ghost', tone: 'neutral' },
  danger: { variant: 'secondary', tone: 'danger' },
} as const;

const classOf = (props: Shared): string =>
  [
    styles.button,
    styles[props.kind ?? 'plain'],
    props.small === true && styles.small,
    props.icon !== undefined && styles.pictured,
  ]
    .filter(Boolean)
    .join(' ');

const Picture = (props: { readonly glyph: IconGlyph | undefined }): JSX.Element => (
  <Show when={props.glyph}>{(glyph) => <Icon glyph={glyph()} class={styles.icon} />}</Show>
);

/** The kit's button takes no tooltip. */
const Titled = (props: {
  readonly title: string | undefined;
  readonly children: JSX.Element;
}): JSX.Element => (
  <Show when={props.title} fallback={props.children}>
    {(title) => (
      <span class={styles.titled} title={title()}>
        {props.children}
      </span>
    )}
  </Show>
);

export function Button(props: ButtonProps): JSX.Element {
  return (
    <Titled title={props.title === undefined ? undefined : withKey(props.title, props.keys)}>
      <KitButton
        variant={LOOKS[props.kind ?? 'plain'].variant}
        tone={LOOKS[props.kind ?? 'plain'].tone}
        type={props.type}
        size={props.small === true ? 'sm' : 'md'}
        fullWidth={props.wide}
        class={classOf(props)}
        disabled={props.disabled}
        loading={props.busy}
        iconStart={<Picture glyph={props.icon} />}
        onClick={(event: MouseEvent) => props.onClick?.(event)}
      >
        {props.children}
      </KitButton>
    </Titled>
  );
}

export function LinkButton(props: LinkButtonProps): JSX.Element {
  return (
    <Titled title={props.title}>
      <Link
        variant={LOOKS[props.kind ?? 'plain'].variant}
        tone={LOOKS[props.kind ?? 'plain'].tone}
        appearance="button"
        href={props.away === true ? (webPage(props.href) ?? '') : props.href}
        external={props.away}
        size={props.small === true ? 'sm' : 'md'}
        fullWidth={props.wide}
        class={classOf(props)}
        iconStart={<Picture glyph={props.icon} />}
        onClick={() => props.onClick?.()}
      >
        {props.children}
      </Link>
    </Titled>
  );
}

export interface IconButtonProps {
  readonly icon: IconGlyph;
  /** Its name, for the ear and as the tooltip. */
  readonly label: string;
  /** The key that does the same: it ends the tooltip. */
  readonly keys?: KeyOf | undefined;
  readonly onClick?: ((event: MouseEvent) => void) | undefined;
  readonly disabled?: boolean | undefined;
  readonly small?: boolean | undefined;
  readonly pressed?: boolean | undefined;
  /** Of a menu it opens: who it is, and whether that is open. */
  readonly control?:
    | {
        readonly id: string;
        readonly 'aria-haspopup': 'menu';
        readonly 'aria-expanded': boolean;
        readonly 'aria-controls': string | undefined;
      }
    | undefined;
}

export function IconButton(props: IconButtonProps): JSX.Element {
  return (
    <KitIcon
      label={withKey(props.label, props.keys)}
      size={props.small === true ? 'sm' : 'md'}
      class={[styles.iconButton, props.small === true && styles.small].filter(Boolean).join(' ')}
      disabled={props.disabled}
      aria-pressed={props.pressed}
      id={props.control?.id}
      aria-haspopup={props.control?.['aria-haspopup']}
      aria-expanded={props.control?.['aria-expanded']}
      aria-controls={props.control?.['aria-controls']}
      onClick={(event: MouseEvent) => props.onClick?.(event)}
    >
      <Icon glyph={props.icon} />
    </KitIcon>
  );
}
