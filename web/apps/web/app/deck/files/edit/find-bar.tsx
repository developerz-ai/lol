// The field for a search in the file that is open, at the top right of its text.

import type { JSX } from '@solidjs/web';
import { iconCaseSensitive } from '@ultimat3/ui/icons/case-sensitive';
import { iconChevronDown } from '@ultimat3/ui/icons/chevron-down';
import { iconChevronUp } from '@ultimat3/ui/icons/chevron-up';
import { iconX } from '@ultimat3/ui/icons/x';
import { onSettled, untrack } from 'solid-js';
import { IconButton } from '../../parts/button';
import { useT } from '../../parts/text';
import { MOST_HITS } from './find';
import styles from './find-bar.module.scss';
import type { Finding } from './finding';

export function FindBar(props: {
  readonly finding: Finding;
  readonly ref: (field: HTMLInputElement) => void;
  /** Escape, or its cross: the keys go back to the text. */
  readonly onClose: () => void;
}): JSX.Element {
  const t = useT();
  const { finding } = untrack(() => props);
  let field: HTMLInputElement | undefined;
  onSettled(() => {
    field?.focus();
    field?.select?.();
  });
  const count = (): string => {
    const all = finding.hits().length;
    if (finding.words() === '') return '';
    if (all === 0) return t('edit.find.none');
    const at = (finding.front() ?? 0) + 1;
    return t(all === MOST_HITS ? 'edit.find.many' : 'edit.find.at', { at, all });
  };
  return (
    <search
      ref={(element) => {
        element.addEventListener('keydown', (event) => {
          if (event.key !== 'Escape') return;
          event.preventDefault();
          event.stopPropagation();
          props.onClose();
        });
      }}
      class={styles.bar}
    >
      <input
        ref={(element) => {
          field = element;
          element.addEventListener('keydown', (event) => {
            if (event.key !== 'Enter' || event.isComposing) return;
            event.preventDefault();
            finding.step(event.shiftKey ? -1 : 1);
          });
          props.ref(element);
        }}
        class={styles.field}
        type="text"
        aria-label={t('edit.find.label')}
        placeholder={t('edit.find.label')}
        value={finding.words()}
        spellcheck="false"
        autocapitalize="none"
        autocomplete="off"
        enterkeyhint="search"
        onInput={(event) => finding.look(event.currentTarget.value)}
      />
      <span class={styles.count} role="status">
        {count()}
      </span>
      <IconButton
        small
        icon={iconCaseSensitive}
        label={t('edit.find.case')}
        pressed={finding.isCase()}
        onClick={() => finding.turnCase()}
      />
      <IconButton
        small
        icon={iconChevronUp}
        label={t('edit.find.before')}
        keys="previousMatch"
        disabled={finding.hits().length === 0}
        onClick={() => finding.step(-1)}
      />
      <IconButton
        small
        icon={iconChevronDown}
        label={t('edit.find.next')}
        keys="nextMatch"
        disabled={finding.hits().length === 0}
        onClick={() => finding.step(1)}
      />
      <IconButton small icon={iconX} label={t('deck.close')} onClick={() => props.onClose()} />
    </search>
  );
}
