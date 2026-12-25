// The folder of a new task: the one it would be, and on a tap the others, newest first, found as
// one types, cloned where they are not. Several, when the same is to be done in each.
import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconCheck } from '@ultimat3/ui/icons/check';
import { iconChevronDown } from '@ultimat3/ui/icons/chevron-down';
import type { Dir } from '@web/protocol';
import { createMemo, createSignal, createUniqueId, For, Show } from 'solid-js';
import { Button } from '../parts/button';
import { TextField } from '../parts/field';
import { duration } from '../parts/format';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import styles from './folder-field.module.scss';
import { cloneable, findDirs, nameOf, type Target } from './pick';

/** Rows shown at once: whoever has more types a letter. */
const MOST = 30;

export interface FolderFieldProps {
  /** `undefined` while the server is asked. */
  readonly dirs: readonly Dir[] | undefined;
  readonly box: string;
  readonly chosen: readonly Target[];
  readonly onChange: (chosen: readonly Target[]) => void;
  /** A terminal opens in one place only. */
  readonly single: boolean;
}

export function FolderField(props: FolderFieldProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const id = createUniqueId();
  const [open, setOpen] = createSignal(false);
  const [many, setMany] = createSignal(false);
  const [query, setQuery] = createSignal('');
  const found = createMemo(() => findDirs(props.dirs ?? [], query()).slice(0, MOST));
  const repo = createMemo(() => cloneable(props.dirs ?? [], query()));
  const has = (target: Target): boolean =>
    props.chosen.some((each) => nameOf(each) === nameOf(target));
  const pick = (target: Target): void => {
    if (many() && !props.single) {
      const rest = props.chosen.filter((each) => nameOf(each) !== nameOf(target));
      props.onChange(rest.length === props.chosen.length ? [...rest, target] : rest);
      return;
    }
    props.onChange([target]);
    setQuery('');
    setOpen(false);
  };
  const words = (): string => {
    if (props.dirs === undefined) return t('start.folderLoading', { box: props.box });
    if (props.chosen.length === 0) return t('start.folderPick');
    return props.chosen.map(nameOf).join(', ');
  };
  const note = (): string => {
    const [one] = props.chosen;
    if (props.chosen.length !== 1 || one === undefined) return '';
    return one.is === 'clone' ? t('start.isCloned') : (one.dir.branch ?? '');
  };
  const Row = (row: { readonly target: Target; readonly children: JSX.Element }): JSX.Element => (
    <li>
      <button
        type="button"
        class={styles.row}
        aria-pressed={has(row.target) ? 'true' : 'false'}
        onClick={() => pick(row.target)}
      >
        <span class={styles.check}>
          <Show when={has(row.target)}>
            <Icon glyph={iconCheck} />
          </Show>
        </span>
        {row.children}
      </button>
    </li>
  );
  return (
    <div class={styles.field}>
      <span class={styles.label} id={id}>
        {props.chosen.length > 1 ? t('start.folders') : t('start.folder')}
      </span>
      <button
        type="button"
        class={styles.chosen}
        aria-expanded={open() ? 'true' : 'false'}
        aria-describedby={id}
        onClick={() => setOpen((was) => !was)}
      >
        <span class={styles.name}>{words()}</span>
        <span class={styles.note}>{note()}</span>
        <Icon glyph={iconChevronDown} />
      </button>
      <Show when={open() && props.dirs !== undefined}>
        <div class={styles.list}>
          <TextField
            bare
            machine
            autofocus={!matchMedia('(pointer: coarse)').matches}
            type="search"
            label={t('start.folderSearch')}
            placeholder={t('start.folderSearch')}
            value={query()}
            onInput={setQuery}
            onEnter={() => {
              const [first] = found();
              const clone = repo();
              if (clone !== undefined) pick({ is: 'clone', repo: clone });
              else if (first !== undefined) pick({ is: 'dir', dir: first });
            }}
          />
          <ul class={styles.rows} aria-label={t('start.folders')}>
            <Show when={repo()}>
              {(name) => (
                <Row target={{ is: 'clone', repo: name() }}>
                  <span class={styles.name}>{t('start.clone', { repo: name() })}</span>
                </Row>
              )}
            </Show>
            <For each={found()}>
              {(dir) => (
                <Row target={{ is: 'dir', dir }}>
                  <span class={styles.name}>{dir.name}</span>
                  <span class={styles.note}>{dir.branch ?? ''}</span>
                  <span class={styles.used}>
                    {t('start.used', {
                      time: duration(t.locale, (deck.now() - dir.usedAt) / 1000),
                    })}
                  </span>
                </Row>
              )}
            </For>
          </ul>
          <Show when={found().length === 0 && repo() === undefined}>
            <p class={styles.none}>
              {query() === '' ? t('start.folderEmpty') : t('start.folderNone')}
            </p>
          </Show>
          <Show when={!props.single && (props.dirs?.length ?? 0) > 1}>
            <Button
              small
              kind="quiet"
              onClick={() => {
                if (many()) setOpen(false);
                setMany((was) => !was);
              }}
            >
              {many() ? t('start.enough') : t('start.more')}
            </Button>
          </Show>
        </div>
      </Show>
    </div>
  );
}
