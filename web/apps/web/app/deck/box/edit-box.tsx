// The name of a server and how much works on it at once.

import type { JSX } from '@solidjs/web';
import type { Box } from '@web/protocol';
import { createSignal } from 'solid-js';
import { Button } from '../parts/button';
import { TextField } from '../parts/field';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import styles from './edit-box.module.scss';

const MOST_AT_ONCE = 16;

/** `undefined` for what is no number of tasks. */
const limitOf = (typed: string): number | undefined => {
  const limit = Number(typed);
  return Number.isInteger(limit) && limit >= 1 && limit <= MOST_AT_ONCE ? limit : undefined;
};

export function EditBox(props: { readonly box: Box; readonly onClose: () => void }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [name, setName] = createSignal(() => props.box.name);
  const [limit, setLimit] = createSignal(() => String(props.box.limit));
  const [error, setError] = createSignal<string | undefined>(undefined);
  const [busy, setBusy] = createSignal(false);
  const save = async (): Promise<void> => {
    if (busy()) return; // Enter is not locked as the button is
    const most = limitOf(limit());
    if (most === undefined) {
      setError(t('deck.edit.limitWrong', { most: MOST_AT_ONCE }));
      return;
    }
    setBusy(true);
    try {
      await deck.call(props.box.id, 'box.edit', {
        box: props.box.id,
        name: name().trim() || props.box.host,
        limit: most,
      });
      props.onClose();
    } catch (caught) {
      setError(problemOf(caught).message);
      setBusy(false);
    }
  };
  return (
    <Sheet
      title={t('deck.edit.title')}
      onClose={props.onClose}
      footer={
        <Button kind="primary" busy={busy()} onClick={() => void save()}>
          {t('deck.edit.save')}
        </Button>
      }
    >
      <div class={styles.fields}>
        <TextField
          label={t('deck.edit.name')}
          value={name()}
          placeholder={props.box.host}
          autofocus
          onInput={setName}
          onEnter={() => void save()}
        />
        <TextField
          label={t('deck.edit.limit')}
          hint={t('deck.edit.limitHint')}
          type="number"
          min={1}
          max={MOST_AT_ONCE}
          value={limit()}
          error={error()}
          onInput={(value) => {
            setLimit(value);
            setError(undefined);
          }}
          onEnter={() => void save()}
        />
      </div>
    </Sheet>
  );
}
