// lol's questions: a tap answers one; of several each has its marked answer, and one button takes
// them all. In words it goes through the composer below.
import type { JSX } from '@solidjs/web';
import type { Ask } from '@web/protocol';
import { createMemo, createSignal, For, Show } from 'solid-js';
import { Button } from '../parts/button';
import { duration } from '../parts/format';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { useDeck } from '../store/context';
import styles from './ask.module.scss';

export interface AskCardProps {
  readonly ask: Ask;
  readonly onAnswer: (picks: readonly number[]) => Promise<void>;
}

export function AskCard(props: AskCardProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const toast = useToast();
  const [changed, setChanged] = createSignal<Readonly<Record<number, number>>>({});
  const [busy, setBusy] = createSignal<string | undefined>();
  const count = (): number => props.ask.questions.length;
  const pick = (question: number): number => changed()[question] ?? 0;
  const until = createMemo((): string => {
    const at = props.ask.until;
    if (at === null) return t('session.ask.waits');
    const left = Math.ceil((at - deck.now()) / 1000);
    if (left <= 0) return t('session.ask.taken');
    const time = duration(t.locale, left);
    return count() === 1 ? t('session.ask.untilOne', { time }) : t('session.ask.until', { time });
  });

  const answer = async (picks: readonly number[], button: string): Promise<void> => {
    if (busy() !== undefined) return;
    setBusy(button);
    try {
      await props.onAnswer(picks);
    } catch (error) {
      toast.fail(error);
    } finally {
      setBusy(undefined);
    }
  };
  const choose = (question: number, option: number): void => {
    if (count() === 1) void answer([option], `${option}`);
    else setChanged((all) => ({ ...all, [question]: option }));
  };

  return (
    <section class={styles.ask} aria-label={t('session.log.asks')}>
      <header class={styles.head}>
        <h2 class={styles.title}>
          <mark class={styles.mark}>{t('session.ask.title', { count: count() })}</mark>
        </h2>
        <p class={styles.until}>{until()}</p>
      </header>
      <For each={props.ask.questions}>
        {(question, at) => (
          <fieldset class={styles.question}>
            <legend class={styles.q}>{question.q}</legend>
            <Show when={question.why}>{(why) => <p class={styles.why}>{why()}</p>}</Show>
            <div class={styles.options}>
              <For each={question.options}>
                {(option, index) => (
                  <button
                    type="button"
                    class={styles.option}
                    aria-pressed={
                      count() === 1 ? undefined : pick(at()) === index() ? 'true' : 'false'
                    }
                    aria-busy={busy() === `${index()}` ? 'true' : undefined}
                    disabled={busy() !== undefined}
                    onClick={() => choose(at(), index())}
                  >
                    <span class={styles.optionText}>{option}</span>
                    <Show when={index() === 0}>
                      <span class={styles.best}>{t('session.ask.best')}</span>
                    </Show>
                  </button>
                )}
              </For>
            </div>
          </fieldset>
        )}
      </For>
      <Show when={count() > 1}>
        <div class={styles.foot}>
          <Button
            kind="primary"
            busy={busy() !== undefined}
            onClick={() =>
              void answer(
                props.ask.questions.map((_, at) => pick(at)),
                'all',
              )
            }
          >
            {t('session.ask.send')}
          </Button>
        </div>
      </Show>
    </section>
  );
}
