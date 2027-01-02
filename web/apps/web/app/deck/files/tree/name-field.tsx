// The name of a new file or folder, or another one for what is there, typed where it will stand.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import type { FileList, Problem } from '@web/protocol';
import {
  createMemo,
  createSignal,
  createUniqueId,
  flush,
  onSettled,
  Show,
  untrack,
} from 'solid-js';
import { asShown } from '../../parts/from-relay';
import { useT } from '../../parts/text';
import { problemOf } from '../../store/error';
import { FileIcon } from '../file-icon';
import { above, from, inFolder, nameOf } from '../paths';
import { usePlainWords } from '../words';
import type { Naming, Waiting } from './model';
import { faultOf, stemOf, targetOf } from './name';
import styles from './tree.module.scss';

export function NameField(props: {
  readonly naming: Naming;
  /** The folder on top of the tree: where it will be is said from there. */
  readonly top: string;
  readonly level: number;
  readonly list: (dir: string) => FileList | undefined;
  /** Rejects with why it can not be called so. */
  readonly onName: (path: string, waiting: () => Waiting) => Promise<void>;
  /** `isBack`: by a key, and the keys go back to the tree. */
  readonly onLeave: (isBack: boolean) => void;
}): JSX.Element {
  const t = useT();
  const words = usePlainWords();
  const id = createUniqueId();
  const { dir, path: was, kind } = untrack(() => props.naming);
  const before = was === undefined ? '' : nameOf(was);
  const [typed, setTyped] = createSignal(before);
  const [why, setWhy] = createSignal<Problem>();
  const [isBusy, setIsBusy] = createSignal(false);
  let field!: HTMLInputElement;
  /** Nobody waits for the server before they write in a new file. Refused, it is for the next name. */
  let early = '';
  let page: HTMLTextAreaElement | undefined;
  const waiting = (): Waiting => {
    const on = document.activeElement;
    return { early, isHere: on === field || on === page };
  };
  const fault = createMemo(() => faultOf({ dir, typed: typed(), was, list: props.list }));
  const said = (): string | undefined => {
    const bad = fault();
    if (bad !== undefined) return t(`tree.name.${bad}`);
    const problem = why();
    return problem === undefined ? undefined : words(problem);
  };
  /** The folder it will be in, with those that are made on the way. */
  const lands = (): string => {
    const into = above(targetOf(dir, typed()) ?? inFolder(dir, '_'));
    return asShown(into === props.top ? nameOf(into) || '/' : from(props.top, into));
  };
  onSettled(() => {
    field.focus();
    field.setSelectionRange(0, stemOf(before, kind));
  });
  const isSame = (): boolean => typed().trim() === before;
  const done = async (): Promise<void> => {
    const path = targetOf(dir, typed());
    if (isBusy() || fault() !== undefined || typed().trim() === '') return;
    if (isSame() || path === undefined) {
      props.onLeave(true);
      return;
    }
    setIsBusy(true);
    flush();
    page?.focus();
    page?.setSelectionRange(early.length, early.length);
    try {
      await props.onName(path, waiting);
    } catch (error) {
      const { isHere } = waiting();
      setWhy(problemOf(error));
      setIsBusy(false);
      if (isHere) field.focus();
    }
  };
  return (
    // A tree holds rows alone.
    // biome-ignore lint/a11y/useFocusableInteractive: the field in it has the keys
    <div
      class={styles.naming}
      role="treeitem"
      aria-level={props.level + 1}
      style={{ '--level': `${props.level}` }}
    >
      <Show when={kind === 'dir'} fallback={<FileIcon name={nameOf(typed()) || 'new'} />}>
        <span class={styles.fold} aria-hidden="true">
          <Icon glyph={iconChevronRight} />
        </span>
      </Show>
      <input
        ref={(element) => {
          field = element;
        }}
        class={styles.field}
        type="text"
        aria-label={t(
          was !== undefined ? 'tree.rename' : kind === 'dir' ? 'tree.newFolder' : 'tree.newFile',
        )}
        aria-invalid={said() === undefined ? undefined : 'true'}
        aria-describedby={id}
        autocomplete="off"
        autocapitalize="none"
        autocorrect="off"
        spellcheck="false"
        enterkeyhint="done"
        readonly={isBusy()}
        value={typed()}
        onInput={(event) => {
          setTyped(event.currentTarget.value);
          setWhy(undefined);
        }}
        // What was typed is not thrown away because the hand went elsewhere.
        onBlur={() => {
          if (!isBusy() && (typed().trim() === '' || isSame())) props.onLeave(false);
        }}
        onKeyDown={(event) => {
          if (event.isComposing) return;
          if (event.key === 'Enter') void done();
          else if (event.key === 'Escape') props.onLeave(true);
          else return;
          // Escape is for the field, and not for the window around it.
          event.preventDefault();
          event.stopPropagation();
        }}
      />
      <Show when={isBusy() && was === undefined && kind === 'file'}>
        <textarea
          ref={(element) => {
            page = element;
            element.value = early;
          }}
          class={styles.early}
          aria-label={t('tree.newFile')}
          onInput={(event) => {
            early = event.currentTarget.value;
          }}
        />
      </Show>
      <Show
        when={said()}
        fallback={
          <p id={id} class={styles.lands}>
            {t('tree.name.lands', { dir: lands() })}
          </p>
        }
      >
        {(text) => (
          <p id={id} class={styles.fault} role="alert">
            {text()}
          </p>
        )}
      </Show>
    </div>
  );
}
