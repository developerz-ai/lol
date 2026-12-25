// What a phone's keyboard has not, in one row over it. A tap here never takes the focus from the
// terminal: the keyboard would close.

import type { JSX } from '@solidjs/web';
import { Icon, type IconGlyph } from '@ultimat3/ui';
import { iconArrowDown } from '@ultimat3/ui/icons/arrow-down';
import { iconArrowLeft } from '@ultimat3/ui/icons/arrow-left';
import { iconArrowRight } from '@ultimat3/ui/icons/arrow-right';
import { iconArrowUp } from '@ultimat3/ui/icons/arrow-up';
import { iconClipboardPaste } from '@ultimat3/ui/icons/clipboard-paste';
import { For, onCleanup } from 'solid-js';
import { useT } from '../parts/text';
import { later } from './browser-host';
import styles from './key-bar.module.scss';
import type { BarKey, Sticky } from './keys';
import { holdKey } from './repeat';

export interface KeyBarProps {
  readonly sticky: Sticky;
  readonly onSticky: () => void;
  readonly onKey: (key: BarKey) => void;
  readonly onType: (text: string) => void;
  readonly onPaste: () => void;
}

const SIGNS = ['|', '/', '-', '~'] as const;

const keepFocus = (event: MouseEvent): void => event.preventDefault();

function Key(props: {
  readonly label: string;
  readonly repeats?: boolean;
  readonly class?: string | undefined;
  readonly pressed?: boolean | undefined;
  readonly onPress: () => void;
  readonly children: JSX.Element;
}): JSX.Element {
  const held = holdKey(() => props.onPress(), later);
  onCleanup(held.up);
  return (
    <button
      type="button"
      tabindex={-1}
      class={[styles.key, props.class] as string[]}
      aria-label={props.label}
      aria-pressed={props.pressed === undefined ? undefined : props.pressed ? 'true' : 'false'}
      onMouseDown={keepFocus}
      onPointerDown={() => {
        if (props.repeats === true) held.down();
      }}
      onPointerUp={() => held.up()}
      onPointerLeave={() => held.up()}
      onPointerCancel={() => held.up()}
      onClick={(event) => {
        // A repeating key did its work when the finger came down; `detail` is 0 for a click no
        // finger made.
        if (props.repeats !== true || event.detail === 0) props.onPress();
      }}
    >
      {props.children}
    </button>
  );
}

export function KeyBar(props: KeyBarProps): JSX.Element {
  const t = useT();
  const arrow = (key: BarKey, label: string, glyph: IconGlyph): JSX.Element => (
    <Key label={label} repeats onPress={() => props.onKey(key)}>
      <Icon glyph={glyph} />
    </Key>
  );
  const ctrl = (): string | undefined => {
    if (props.sticky === 'off') return styles.word;
    return `${styles.word} ${props.sticky === 'once' ? styles.once : styles.locked}`;
  };
  return (
    <div class={styles.bar} role="toolbar" aria-label={t('term.keys.label')}>
      <Key label={t('term.keys.esc')} class={styles.word} onPress={() => props.onKey('esc')}>
        {t('term.keys.escShort')}
      </Key>
      <Key label={t('term.keys.tab')} class={styles.word} onPress={() => props.onKey('tab')}>
        {t('term.keys.tabShort')}
      </Key>
      <Key
        label={t('term.keys.ctrl')}
        class={ctrl()}
        pressed={props.sticky !== 'off'}
        onPress={() => props.onSticky()}
      >
        {t('term.keys.ctrlShort')}
      </Key>
      {arrow('left', t('term.keys.left'), iconArrowLeft)}
      {arrow('up', t('term.keys.up'), iconArrowUp)}
      {arrow('down', t('term.keys.down'), iconArrowDown)}
      {arrow('right', t('term.keys.right'), iconArrowRight)}
      <For each={SIGNS}>
        {(sign) => (
          <Key label={sign} onPress={() => props.onType(sign)}>
            {sign}
          </Key>
        )}
      </For>
      <Key label={t('term.keys.paste')} onPress={() => props.onPaste()}>
        <Icon glyph={iconClipboardPaste} />
      </Key>
    </div>
  );
}
