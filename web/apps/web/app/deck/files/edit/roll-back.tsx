// A file as the last commit has it. What was changed since is lost with it, so it is done to the text
// that somebody has seen, and to no other: an agent may have written it while they were asked.

import type { JSX } from '@solidjs/web';
import { createSignal, flush, Show } from 'solid-js';
import { Confirm } from '../../parts/sheet';
import { useT } from '../../parts/text';
import { problemOf } from '../../store/error';
import type { Deck, DeckId } from '../../store/types';
import type { Held } from './held';

interface Question {
  /** The text it is about, by its stamp. */
  readonly seen: string;
  /** The answer to the one before came too late. */
  readonly isAgain?: true;
}

export interface RollBack {
  /** Whether all that was changed is to go. */
  readonly ask: () => void;
  readonly question: () => Question | undefined;
  readonly confirm: (question: Question) => Promise<void>;
  readonly close: (question: Question) => void;
  /** Of a file that is gone: nothing is lost, so nobody is asked. */
  readonly bringBack: () => Promise<void>;
  readonly busy: () => boolean;
}

export const createRollBack = (
  deck: Pick<Deck, 'call'>,
  file: {
    readonly box: DeckId;
    readonly path: string;
    readonly held: Held;
    readonly isGone: () => boolean;
    /** It is there again, or another text than before. */
    readonly onBack: () => Promise<void>;
    /** Git is to be asked about it. */
    readonly onSaid: () => void;
  },
): RollBack => {
  const { box, path, held } = file;
  const [question, setQuestion] = createSignal<Question>();
  const [busy, setBusy] = createSignal(false);
  /** `null`: that it is gone. */
  const restore = async (seen: string | null): Promise<void> => {
    try {
      await deck.call(box, 'files.restore', { box, path, seen });
    } catch (error) {
      if (problemOf(error).code !== 'changed') throw error;
      // Another text by now, or there after all: that one is shown, and somebody is asked about it.
      await held.read();
      flush();
      const now = held.known();
      if (now === undefined || held.why() !== undefined) throw error;
      if (file.isGone()) await file.onBack();
      file.onSaid();
      setQuestion({ seen: now.stamp, isAgain: true });
      return;
    }
    held.drop();
    await file.onBack();
    file.onSaid();
  };
  return {
    ...{ question, busy },
    ask: () => {
      // With a text of their own they have seen what that was typed in.
      const seen = held.draft()?.stamp ?? held.known()?.stamp;
      if (seen !== undefined) setQuestion({ seen });
    },
    confirm: ({ seen }) => restore(seen),
    // Not the one that has come in its place.
    close: (one) => setQuestion((now) => (now === one ? undefined : now)),
    bringBack: async () => {
      setBusy(true);
      await restore(null).catch(held.fail);
      setBusy(false);
    },
  };
};

export function RollBackQuestion(props: {
  readonly name: string;
  readonly of: RollBack;
}): JSX.Element {
  const t = useT();
  return (
    <Show when={props.of.question()} keyed>
      {(one) => (
        <Confirm
          title={t('edit.revertTitle', { name: props.name })}
          action={t('edit.revert')}
          onConfirm={() => props.of.confirm(one)}
          onClose={() => props.of.close(one)}
        >
          {t(one.isAgain === true ? 'edit.revertAgain' : 'edit.revertWords')}
        </Confirm>
      )}
    </Show>
  );
}
