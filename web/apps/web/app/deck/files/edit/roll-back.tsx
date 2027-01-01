// A file as the last commit has it. What was changed since is lost with it, so it is done to the text
// that somebody has seen, and to no other: an agent may have written it while they were asked.

import type { JSX } from '@solidjs/web';
import { createSignal, flush, Show } from 'solid-js';
import { Button } from '../../parts/button';
import { Confirm } from '../../parts/sheet';
import { useT } from '../../parts/text';
import { problemOf } from '../../store/error';
import type { Deck, DeckId } from '../../store/types';
import styles from './file.module.scss';
import type { Held } from './held';

interface Question {
  /** The text it is about, by its stamp; `null`: that the file is gone. */
  readonly seen: string | null;
  /** Another text of it is staged, and goes with it. */
  readonly isStaged: boolean;
  /** It is about the text of the server alone: what somebody has typed beside it stays. */
  readonly isTheirs: boolean;
}

export interface RollBack {
  /** Whether all that was changed is to go. */
  readonly ask: () => void;
  readonly question: () => Question | undefined;
  readonly confirm: (question: Question) => Promise<void>;
  readonly close: () => void;
  /** Of a file that is gone: nothing is lost, so nobody is asked. */
  readonly bringBack: () => Promise<void>;
  readonly busy: () => boolean;
  /** The answer came too late, and what is there now is shown. */
  readonly isLate: () => boolean;
  readonly forget: () => void;
}

export const createRollBack = (
  deck: Pick<Deck, 'call'>,
  file: {
    readonly box: DeckId;
    readonly path: string;
    readonly held: Held;
    readonly isStaged: () => boolean;
    /** What the server has is what is shown, and not what somebody has typed. */
    readonly isTheirs: () => boolean;
    readonly showTheirs: (isOn: boolean) => void;
    /** It is there, whatever git has said last. */
    readonly onThere: () => void;
    /** Git is to be asked about it. */
    readonly onSaid: () => void;
  },
): RollBack => {
  const { box, path, held } = file;
  const [question, setQuestion] = createSignal<Question>();
  const [busy, setBusy] = createSignal(false);
  const [isLate, setIsLate] = createSignal(false);
  const restore = async ({ seen, isStaged, isTheirs }: Question): Promise<void> => {
    const mine = held.draft();
    try {
      const told = isStaged ? { isStagedToo: true } : {};
      await deck.call(box, 'files.restore', { box, path, seen, ...told });
    } catch (error) {
      if (problemOf(error).code !== 'changed') throw error;
      file.onSaid();
      // Another text by now, or there after all. It is shown, and somebody has to ask for it anew:
      // a question that lies over it would be answered before it is read.
      await held.read();
      flush();
      if (held.known() === undefined || held.why() !== undefined) throw error;
      file.onThere();
      file.showTheirs(held.draft() !== undefined);
      setIsLate(true);
      return;
    }
    if (isTheirs) file.showTheirs(false);
    file.onThere();
    // What was typed goes with the rest, but not before there is a text to read in its place.
    await held.read(isTheirs ? undefined : mine);
    file.onSaid();
  };
  const about = (seen: string | null): Question => ({
    ...{ seen, isStaged: file.isStaged(), isTheirs: file.isTheirs() },
  });
  return {
    ...{ question, busy, isLate },
    ask: () => {
      const theirs = held.known()?.stamp;
      // With a text of their own they have seen what that was typed in.
      const seen = file.isTheirs() ? theirs : (held.draft()?.stamp ?? theirs);
      if (seen === undefined) return;
      setIsLate(false);
      setQuestion(about(seen));
    },
    confirm: restore,
    close: () => setQuestion(undefined),
    bringBack: async () => {
      const gone = about(null);
      if (gone.isStaged) {
        setQuestion(gone);
        return;
      }
      setBusy(true);
      await restore(gone).catch(held.fail);
      setBusy(false);
    },
    forget: () => setIsLate(false),
  };
};

export function RollBackQuestion(props: {
  readonly name: string;
  readonly of: RollBack;
}): JSX.Element {
  const t = useT();
  const words = ({ isStaged, isTheirs }: Question): string =>
    [
      t('edit.revertWords'),
      ...(isStaged ? [t('edit.revertStaged')] : []),
      ...(isTheirs ? [t('edit.revertKeeps')] : []),
    ].join(' ');
  return (
    <Show when={props.of.question()}>
      {(question) => (
        <Confirm
          title={t('edit.revertTitle', { name: props.name })}
          action={t('edit.revert')}
          onConfirm={() => props.of.confirm(question())}
          onClose={props.of.close}
        >
          {words(question())}
        </Confirm>
      )}
    </Show>
  );
}

/** Over what is there now, instead of what somebody has agreed to lose. */
export function LateNote(props: {
  /** Back to what somebody has typed; unset where that is what is shown. */
  readonly onBack: (() => void) | undefined;
}): JSX.Element {
  const t = useT();
  return (
    <div class={styles.note}>
      <span class={styles.words} role="status">
        {t('edit.revertLate')}
      </span>
      <Show when={props.onBack}>
        {(back) => (
          <Button small onClick={() => back()()}>
            {t('edit.back')}
          </Button>
        )}
      </Show>
    </div>
  );
}
